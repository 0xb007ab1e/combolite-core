/* Metrics spine — Cost group (ADR-0014 M1, ADR-0015).
 *
 * A THIN CONVENTION over the verified cdb_ts time-series engine +
 * cdb_decimal_agg + the shared value codec. It records and reads the JEV
 * metrics-spine "Cost" group end-to-end with ZERO new on-disk / wire / CMBQL
 * format: every Cost sample is an ordinary cdb_ts point in an ordinary series.
 * If a reader of this module finds itself inventing a record layout, STOP —
 * that is the rejected FORK A alternative (ADR-0014).
 *
 * ---------------------------------------------------------------- data model
 *
 * A Cost sample is one cdb_ts point
 *
 *     { ts, { phase: STRING, step: STRING, value: DECIMAL } }
 *
 * appended to the series named "g/cost/<metric>" (metric in {tokens, usd}),
 * tagged with the sorted tag set { run=<id>, repo=<r>, role=<role> }, inside
 * tenant T's cdb_ts store.
 *
 *   - The (metric x run x repo x role) tuple SELECTS the series. These tags are
 *     low-cardinality and the retention unit (a run), so they are the series
 *     key.
 *   - phase and step are HIGH-churn within a run, so they live in the point
 *     PAYLOAD, never as tags. Read-time grouping folds over them. This bounds
 *     the live-series count to (live runs) x (metrics) — it does NOT grow with
 *     the number of phases or steps recorded (the cardinality guarantee,
 *     ADR-0015 D3). Keying phase/step as tags instead would multiply the series
 *     count by phases x steps and reopen FORK A.
 *   - value is a DECIMAL (scale + shortest big-endian two's-complement unscaled
 *     integer). The whole value path — encode, store, aggregate — is exact
 *     decimal via cdb_decimal_agg; there is NO float anywhere in it. Cost and
 *     token totals are money-adjacent, so exactness is an integrity
 *     requirement (ADR-0015 D4).
 *
 * Read:
 *   - sum_by_phase  — range-scan one series, GROUP BY the phase payload field,
 *                     exact decimal SUM per phase (the required M1 read).
 *   - sum_by_run    — over a run set, GROUP BY the run tag, exact decimal SUM
 *                     per run.
 *   - scan          — select one series, range-scan, emit the raw
 *                     (ts, phase, step, value) points with no grouping (the
 *                     ad-hoc / trailing-partial-bucket drill-down path).
 *
 * ---------------------------------------------------------------- tenancy
 *
 * The store is caller-supplied and IS the tenant boundary (a per-tenant
 * enclave; structural isolation, ADR-0015 D7). This module NEVER derives or
 * reads a tenant from any tag or payload — spoofing a run/repo/role tag cannot
 * select another tenant's store, because the store is a parameter. Tenant
 * selection is the caller's (the serve seam's) duty, not this module's.
 *
 * ---------------------------------------------------------------- house style
 *
 * No heap: every working buffer is caller-owned and bounded (ADR-0002). Every
 * untrusted input (tag strings, field bytes, value_len, buffer caps) is
 * length-checked and fails closed with a typed cdb_status; nothing is appended
 * or partially emitted on a rejected call. */
#ifndef CDB_METRICS_H
#define CDB_METRICS_H

#include <stddef.h>
#include <stdint.h>

#include "combolite/cdb_common.h"
#include "cdb_db.h"
#include "cdb_decimal_agg.h"

/* --- Convention constants: ONE source of truth, human-greppable (ADR-0015). */

/* Group prefix (enables per-group rollup by name prefix in a later slice). */
#define CDB_METRICS_COST_PREFIX "g/cost/"

/* The two Cost meters' series names. */
#define CDB_METRICS_SERIES_COST_TOKENS "g/cost/tokens"
#define CDB_METRICS_SERIES_COST_USD "g/cost/usd"

/* Series tag keys (the series is keyed by the sorted set of these). */
#define CDB_METRICS_TAG_RUN "run"
#define CDB_METRICS_TAG_REPO "repo"
#define CDB_METRICS_TAG_ROLE "role"

/* Point payload field IDs, strictly increasing (cdb_ts/value requirement). */
#define CDB_METRICS_FIELD_PHASE 1u
#define CDB_METRICS_FIELD_STEP 2u
#define CDB_METRICS_FIELD_VALUE 3u

/* Series definition defaults for a Cost series (ADR-0015 D10): millisecond
 * precision, a one-hour window, no change-of-value folding (every sample is
 * kept). Pinned here so the convention is a single constant, not scattered. */
#define CDB_METRICS_TS_PRECISION CDB_TS_MILLIS
#define CDB_METRICS_TS_WINDOW_MS 3600000

/* Bounds (fail-closed; untrusted-input limits). */
#define CDB_METRICS_TAG_VALUE_MAX 128u /* longest run/repo/role tag value   */
#define CDB_METRICS_FIELD_STR_MAX 128u /* longest phase/step payload string  */
#define CDB_METRICS_KEY_MAX 128u       /* a grouping-row key (phase or run)   */

/* Recommended minimum caller work buffer for a record call, and a minimum
 * range-scan buffer able to hold at least one encoded Cost point. */
#define CDB_METRICS_RECORD_WORK_MIN 1024u
#define CDB_METRICS_SCAN_BUF_MIN 1024u

/* The Cost meters. The integer value maps to a series name; any other value is
 * CDB_E_INVALID_ARG (fail closed). */
typedef enum cdb_metric { CDB_METRIC_COST_TOKENS = 1, CDB_METRIC_COST_USD = 2 } cdb_metric;

/* Selector for a single Cost series: a meter plus the three tag values. */
typedef struct cdb_metrics_selector {
    int metric;
    const char *run;
    const char *repo;
    const char *role;
} cdb_metrics_selector;

/* One grouped exact-decimal SUM row (sum_by_phase / sum_by_run). key is the
 * grouping key (the phase string, or the run tag). The caller supplies an array
 * of these as BOTH the grouping scratch and the output: `agg` is the module's
 * internal accumulator during the fold, finalized in place into value_* on
 * return. A row's value_len is nonzero only once finalized. */
typedef struct cdb_metrics_sum_row {
    char key[CDB_METRICS_KEY_MAX];
    size_t key_len;
    cdb_decimal_agg agg; /* internal: accumulator, reused for the finalize */
    uint64_t value_scale;
    uint8_t value_unscaled_be[CDB_DEC_EMIT_MAX];
    size_t value_len;
} cdb_metrics_sum_row;

/* One raw drill-down point (scan). */
typedef struct cdb_metrics_point {
    int64_t ts;
    char phase[CDB_METRICS_FIELD_STR_MAX];
    size_t phase_len;
    char step[CDB_METRICS_FIELD_STR_MAX];
    size_t step_len;
    uint64_t value_scale;
    uint8_t value_unscaled_be[CDB_DEC_EMIT_MAX];
    size_t value_len;
} cdb_metrics_point;

/* A safe upper bound, in bytes, for the record work buffer. */
size_t cdb_metrics_record_work_size(void);

/* Records one Cost sample (FR1/FR2/FR3). Builds the series name from `metric`,
 * gets-or-creates the series with the sorted tags { run, repo, role } and the
 * { phase, step, value } definition, encodes the point object into the
 * caller-owned `work` buffer, and appends it to `store`. When no transaction is
 * open it wraps the create+append in its own transaction (committed on success,
 * aborted on failure); when one is already open it joins it.
 *
 * value: a DECIMAL — `value_scale` and `value_unscaled_be[0..value_len)` in
 * shortest big-endian two's complement.
 *
 * Fail-closed (nothing appended): a NULL db/work/value, an unknown `metric`, a
 * NULL run/repo/role/phase/step, a tag value over CDB_METRICS_TAG_VALUE_MAX, a
 * phase/step over CDB_METRICS_FIELD_STR_MAX, value_len 0 or over
 * CDB_DEC_MAX_BYTES, a non-canonical decimal, or a `work` buffer too small all
 * return a typed cdb_status (CDB_E_INVALID_ARG / CDB_E_BUFFER_TOO_SMALL). */
cdb_status cdb_metrics_record_cost(cdb_db *db, uint64_t store, int metric, const char *run,
                                   const char *repo, const char *role, const char *phase,
                                   const char *step, uint64_t value_scale,
                                   const uint8_t *value_unscaled_be, size_t value_len, int64_t ts,
                                   uint8_t *work, size_t work_cap);

/* Aggregate read, GROUP BY phase (FR4, the required M1 read). Range-scans the
 * one series `sel` selects over [from, to), groups points by their `phase`
 * payload field, and folds each group's `value` into an exact decimal SUM.
 * `scan_buf[0..scan_cap)` backs the range reads; `rows[0..rows_cap)` is the
 * grouping scratch and the output. On return *n_rows groups are finalized.
 *
 * Fail-closed: more distinct phases than rows_cap -> CDB_E_BUFFER_TOO_SMALL with
 * *n_rows = 0 (no partial result); a missing series -> CDB_OK with *n_rows = 0. */
cdb_status cdb_metrics_cost_sum_by_phase(cdb_db *db, uint64_t store,
                                         const cdb_metrics_selector *sel, int64_t from, int64_t to,
                                         uint8_t *scan_buf, size_t scan_cap,
                                         cdb_metrics_sum_row *rows, size_t rows_cap,
                                         size_t *n_rows);

/* Aggregate read, GROUP BY run (FR5). Over the run set `runs[0..nruns)` (each a
 * series (metric, run, repo, role)), folds every point's `value` into an exact
 * decimal SUM per run. Emits one row per run that has points, keyed by the run
 * tag. Same buffers/semantics as sum_by_phase. A run whose series is missing
 * contributes no row. */
cdb_status cdb_metrics_cost_sum_by_run(cdb_db *db, uint64_t store, int metric, const char *repo,
                                       const char *role, const char *const *runs, size_t nruns,
                                       int64_t from, int64_t to, uint8_t *scan_buf, size_t scan_cap,
                                       cdb_metrics_sum_row *rows, size_t rows_cap, size_t *n_rows);

/* Drill-down scan (FR6). Selects the one series `sel` and emits its raw points
 * over [from, to), oldest first, as (ts, phase, step, value), no grouping.
 * `scan_buf[0..scan_cap)` backs the range reads; `out[0..out_cap)` receives the
 * points.
 *
 * Fail-closed: more points than out_cap -> CDB_E_BUFFER_TOO_SMALL with
 * *n_out = 0; a missing series -> CDB_OK with *n_out = 0. */
cdb_status cdb_metrics_cost_scan(cdb_db *db, uint64_t store, const cdb_metrics_selector *sel,
                                 int64_t from, int64_t to, uint8_t *scan_buf, size_t scan_cap,
                                 cdb_metrics_point *out, size_t out_cap, size_t *n_out);

#endif /* CDB_METRICS_H */
