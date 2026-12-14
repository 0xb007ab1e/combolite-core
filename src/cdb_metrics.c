/* Metrics spine — Cost group (ADR-0014 M1, ADR-0015). See cdb_metrics.h for
 * the data model, the cardinality guarantee, and the structural-tenancy note.
 *
 * This file composes cdb_ts (series/tags/append/range), cdb_decimal_agg (exact
 * decimal SUM) and the shared value codec ONLY. It introduces no new on-disk,
 * wire or CMBQL format. */
#include "cdb_metrics.h"

#include <string.h>

#include "combolite/cdb_value.h"
#include "cdb_ts.h"

/* Rows drained from cdb_ts_range per batch (bounded, stack-resident). */
#define SCAN_ROWS 64u

size_t cdb_metrics_record_work_size(void)
{
    return CDB_METRICS_RECORD_WORK_MIN;
}

/* Maps a Cost meter to its series name (FR2). An unknown meter is rejected
 * (fail closed). */
static cdb_status series_name_for(int metric, const char **name, size_t *len)
{
    switch (metric) {
    case CDB_METRIC_COST_TOKENS:
        *name = CDB_METRICS_SERIES_COST_TOKENS;
        *len = sizeof(CDB_METRICS_SERIES_COST_TOKENS) - 1u;
        return CDB_OK;
    case CDB_METRIC_COST_USD:
        *name = CDB_METRICS_SERIES_COST_USD;
        *len = sizeof(CDB_METRICS_SERIES_COST_USD) - 1u;
        return CDB_OK;
    default: return CDB_E_INVALID_ARG;
    }
}

/* Length of a required, non-NULL C string, rejecting NULL or any string longer
 * than `max` (no NUL within max+1 bytes). Bounds every untrusted string input. */
static cdb_status bounded_len(const char *s, size_t max, size_t *out)
{
    size_t i;
    if (s == NULL)
        return CDB_E_INVALID_ARG;
    for (i = 0; i <= max; i++) {
        if (s[i] == '\0') {
            *out = i;
            return CDB_OK;
        }
    }
    return CDB_E_INVALID_ARG; /* oversize: no terminator within the bound */
}

/* Builds the sorted-set tag array { run, repo, role }. cdb_ts_series sorts the
 * tags by key internally, so the listed order here is immaterial to the key. */
static void build_tags(cdb_ts_tag tags[3], const char *run, size_t run_len, const char *repo,
                       size_t repo_len, const char *role, size_t role_len)
{
    tags[0].key = CDB_METRICS_TAG_RUN;
    tags[0].key_len = sizeof(CDB_METRICS_TAG_RUN) - 1u;
    tags[0].value = run;
    tags[0].value_len = run_len;
    tags[1].key = CDB_METRICS_TAG_REPO;
    tags[1].key_len = sizeof(CDB_METRICS_TAG_REPO) - 1u;
    tags[1].value = repo;
    tags[1].value_len = repo_len;
    tags[2].key = CDB_METRICS_TAG_ROLE;
    tags[2].key_len = sizeof(CDB_METRICS_TAG_ROLE) - 1u;
    tags[2].value = role;
    tags[2].value_len = role_len;
}

/* The pinned Cost series definition: { phase:STRING, step:STRING,
 * value:DECIMAL } with field IDs strictly increasing (FR2/FR3, ADR-0015 D10). */
static cdb_ts_def cost_def(void)
{
    cdb_ts_def d;
    memset(&d, 0, sizeof d);
    d.precision = (uint8_t)CDB_METRICS_TS_PRECISION;
    d.window = CDB_METRICS_TS_WINDOW_MS;
    d.change_of_value = 0;
    d.nfields = 3;
    d.fields[0].id = CDB_METRICS_FIELD_PHASE;
    d.fields[0].type = (uint8_t)CDB_TYPE_STRING;
    d.fields[1].id = CDB_METRICS_FIELD_STEP;
    d.fields[1].type = (uint8_t)CDB_TYPE_STRING;
    d.fields[2].id = CDB_METRICS_FIELD_VALUE;
    d.fields[2].type = (uint8_t)CDB_TYPE_DECIMAL;
    return d;
}

/* Encodes one point object { phase, step, value } into the caller's work
 * buffer. value is written as a DECIMAL — exact, never float (FR3). */
static cdb_status encode_point(cdb_byte_order order, const char *phase, size_t phase_len,
                               const char *step, size_t step_len, uint64_t scale,
                               const uint8_t *unscaled, size_t ulen, uint8_t *work, size_t work_cap,
                               size_t *out_len)
{
    cdb_value_writer w;
    cdb_value_writer_init(&w, work, work_cap, order, CDB_DECIMAL_UNBOUNDED);
    cdb_value_begin_object(&w);
    cdb_value_field(&w, CDB_METRICS_FIELD_PHASE);
    cdb_value_write_string(&w, phase, phase_len);
    cdb_value_field(&w, CDB_METRICS_FIELD_STEP);
    cdb_value_write_string(&w, step, step_len);
    cdb_value_field(&w, CDB_METRICS_FIELD_VALUE);
#ifdef CDB_METRICS_CHAOS
    /* Chaos lever (AC8, ADR-0015 D11): deliberately mis-encode the DECIMAL
     * value by shifting its scale, so byte-exact round-trip and SUM assertions
     * fail. Compiled ONLY in a dedicated -DCDB_METRICS_CHAOS build (the
     * red->green proof); the shipped/default core carries ZERO chaos code. */
    cdb_value_write_decimal(&w, scale + 1u, unscaled, ulen);
#else
    cdb_value_write_decimal(&w, scale, unscaled, ulen);
#endif
    cdb_value_end_object(&w);
    if (w.error != CDB_OK)
        return w.error;
    *out_len = cdb_value_writer_len(&w);
    return CDB_OK;
}

cdb_status cdb_metrics_record_cost(cdb_db *db, uint64_t store, int metric, const char *run,
                                   const char *repo, const char *role, const char *phase,
                                   const char *step, uint64_t value_scale,
                                   const uint8_t *value_unscaled_be, size_t value_len, int64_t ts,
                                   uint8_t *work, size_t work_cap)
{
    const char *name;
    size_t name_len, run_len, repo_len, role_len, phase_len, step_len, enc_len = 0;
    cdb_ts_tag tags[3];
    cdb_ts_def def;
    cdb_ts_in in;
    uint64_t series = 0;
    int created = 0, owned_tx = 0;
    cdb_status s;

    if (db == NULL || work == NULL || value_unscaled_be == NULL)
        return CDB_E_INVALID_ARG;
    if (value_len == 0 || value_len > CDB_DEC_MAX_BYTES)
        return CDB_E_INVALID_ARG;
    if ((s = series_name_for(metric, &name, &name_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(run, CDB_METRICS_TAG_VALUE_MAX, &run_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(repo, CDB_METRICS_TAG_VALUE_MAX, &repo_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(role, CDB_METRICS_TAG_VALUE_MAX, &role_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(phase, CDB_METRICS_FIELD_STR_MAX, &phase_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(step, CDB_METRICS_FIELD_STR_MAX, &step_len)) != CDB_OK)
        return s;

    build_tags(tags, run, run_len, repo, repo_len, role, role_len);
    def = cost_def();
    if ((s = encode_point(db->pager.order, phase, phase_len, step, step_len, value_scale,
                          value_unscaled_be, value_len, work, work_cap, &enc_len))
        != CDB_OK)
        return s;

    if (!db->in_tx) {
        if ((s = cdb_tx_begin(db, CDB_DURABILITY_DEFAULT)) != CDB_OK)
            return s;
        owned_tx = 1;
    }
    s = cdb_ts_series(db, store, name, name_len, tags, 3, &def, &series, &created);
    if (s == CDB_OK) {
        in.ts = ts;
        in.use_clock = 0;
        in.values = work;
        in.len = enc_len;
        s = cdb_ts_append(db, store, series, &in, 1);
    }
    if (owned_tx) {
        if (s == CDB_OK)
            s = cdb_tx_commit(db);
        else
            (void)cdb_tx_abort(db);
    }
    return s;
}

/* --- Reads: range-scan helpers shared by the aggregate and drill-down paths. */

typedef cdb_status (*point_fn)(void *ctx, int64_t ts, const cdb_value *obj, cdb_byte_order order);

/* Resolves the series (no def -> lookup) and streams its points over [from, to)
 * through `fn`, in bounded batches with a caller-owned scan buffer. A missing
 * series is not an error — it is simply zero points. */
static cdb_status scan_series(cdb_db *db, uint64_t store, const char *name, size_t name_len,
                              const cdb_ts_tag *tags, size_t ntags, int64_t from, int64_t to,
                              uint8_t *buf, size_t cap, point_fn fn, void *ctx)
{
    cdb_byte_order order = db->pager.order;
    uint64_t series = 0;
    int created = 0;
    int64_t cur = from;
    cdb_status s;

    s = cdb_ts_series(db, store, name, name_len, tags, ntags, NULL, &series, &created);
    if (s == CDB_E_NOT_FOUND)
        return CDB_OK;
    if (s != CDB_OK)
        return s;

    while (cur < to) {
        cdb_ts_row rows[SCAN_ROWS];
        size_t n = 0, i;
        int64_t next = to;
        s = cdb_ts_range(db, store, series, cur, to, buf, cap, rows, SCAN_ROWS, &n, &next);
        if (s != CDB_OK)
            return s;
        for (i = 0; i < n; i++) {
            cdb_value obj;
            s = cdb_value_read(buf + rows[i].off, rows[i].len, order, &obj);
            if (s != CDB_OK)
                return s;
            if (obj.type != CDB_TYPE_OBJECT)
                return CDB_E_MALFORMED;
            s = fn(ctx, rows[i].ts, &obj, order);
            if (s != CDB_OK)
                return s;
        }
        if (n == 0 || next <= cur) /* no progress: bounded exit (fail safe) */
            break;
        cur = next;
    }
    return CDB_OK;
}

/* Reads a required DECIMAL field; a missing field or wrong type is malformed. */
static cdb_status get_decimal(const cdb_value *obj, cdb_byte_order order, uint64_t field,
                              uint64_t *scale, const uint8_t **u, size_t *ulen)
{
    cdb_value v;
    int found = 0;
    cdb_status s = cdb_value_object_get(obj, order, field, &v, &found);
    if (s != CDB_OK)
        return s;
    if (!found || v.type != CDB_TYPE_DECIMAL)
        return CDB_E_MALFORMED;
    *scale = v.as.decimal.scale;
    *u = v.as.decimal.unscaled;
    *ulen = v.as.decimal.unscaled_len;
    return CDB_OK;
}

/* Reads a required STRING field into a bounded caller buffer; a missing field,
 * wrong type, or over-long value fails closed (defense in depth on read). */
static cdb_status copy_string(const cdb_value *obj, cdb_byte_order order, uint64_t field, char *dst,
                              size_t dst_cap, size_t *dst_len)
{
    cdb_value v;
    int found = 0;
    cdb_status s = cdb_value_object_get(obj, order, field, &v, &found);
    if (s != CDB_OK)
        return s;
    if (!found || v.type != CDB_TYPE_STRING)
        return CDB_E_MALFORMED;
    if (v.payload_len > dst_cap)
        return CDB_E_BUFFER_TOO_SMALL;
    if (v.payload_len)
        memcpy(dst, v.payload, v.payload_len);
    *dst_len = v.payload_len;
    return CDB_OK;
}

/* Finds the grouping row whose key equals key[0..key_len), or allocates the
 * next free row. Returns CDB_E_BUFFER_TOO_SMALL when rows_cap is exhausted. */
static cdb_status group_slot(cdb_metrics_sum_row *rows, size_t rows_cap, size_t *n, const char *key,
                             size_t key_len, cdb_metrics_sum_row **out)
{
    size_t i;
    if (key_len > CDB_METRICS_KEY_MAX)
        return CDB_E_BUFFER_TOO_SMALL;
    for (i = 0; i < *n; i++) {
        if (rows[i].key_len == key_len
            && (key_len == 0 || memcmp(rows[i].key, key, key_len) == 0)) {
            *out = &rows[i];
            return CDB_OK;
        }
    }
    if (*n >= rows_cap)
        return CDB_E_BUFFER_TOO_SMALL;
    {
        cdb_metrics_sum_row *r = &rows[*n];
        memset(r, 0, sizeof *r);
        cdb_decimal_agg_reset(&r->agg);
        if (key_len)
            memcpy(r->key, key, key_len);
        r->key_len = key_len;
        *out = r;
        (*n)++;
    }
    return CDB_OK;
}

/* Context for a SUM fold: the group keyed on `by_phase` (the phase field) or on
 * a fixed run key (`by_run`, one series at a time). */
typedef struct sum_ctx {
    cdb_metrics_sum_row *rows;
    size_t rows_cap;
    size_t *n;
    int by_phase; /* 1: group by the phase payload; 0: group by fixed_key  */
    const char *fixed_key;
    size_t fixed_key_len;
} sum_ctx;

static cdb_status sum_fold(void *vctx, int64_t ts, const cdb_value *obj, cdb_byte_order order)
{
    sum_ctx *c = (sum_ctx *)vctx;
    cdb_metrics_sum_row *row = NULL;
    const uint8_t *u = NULL;
    uint64_t scale = 0;
    size_t ulen = 0;
    char phase[CDB_METRICS_FIELD_STR_MAX];
    size_t phase_len = 0;
    cdb_status s;
    (void)ts;

    if (c->by_phase) {
        if ((s = copy_string(obj, order, CDB_METRICS_FIELD_PHASE, phase, sizeof phase, &phase_len))
            != CDB_OK)
            return s;
        s = group_slot(c->rows, c->rows_cap, c->n, phase, phase_len, &row);
    } else {
        s = group_slot(c->rows, c->rows_cap, c->n, c->fixed_key, c->fixed_key_len, &row);
    }
    if (s != CDB_OK)
        return s;
    if ((s = get_decimal(obj, order, CDB_METRICS_FIELD_VALUE, &scale, &u, &ulen)) != CDB_OK)
        return s;
    return cdb_decimal_agg_add(&row->agg, scale, u, ulen);
}

/* Finalizes each used row's accumulator into its exact-decimal SUM output. */
static cdb_status finalize_rows(cdb_metrics_sum_row *rows, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        cdb_status s =
            cdb_decimal_agg_sum(&rows[i].agg, &rows[i].value_scale, rows[i].value_unscaled_be,
                                CDB_DEC_EMIT_MAX, &rows[i].value_len);
        if (s != CDB_OK)
            return s;
    }
    return CDB_OK;
}

cdb_status cdb_metrics_cost_sum_by_phase(cdb_db *db, uint64_t store,
                                         const cdb_metrics_selector *sel, int64_t from, int64_t to,
                                         uint8_t *scan_buf, size_t scan_cap,
                                         cdb_metrics_sum_row *rows, size_t rows_cap, size_t *n_rows)
{
    const char *name;
    size_t name_len, run_len, repo_len, role_len, n = 0;
    cdb_ts_tag tags[3];
    sum_ctx ctx;
    cdb_status s;

    if (db == NULL || sel == NULL || scan_buf == NULL || rows == NULL || n_rows == NULL)
        return CDB_E_INVALID_ARG;
    *n_rows = 0;
    if ((s = series_name_for(sel->metric, &name, &name_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(sel->run, CDB_METRICS_TAG_VALUE_MAX, &run_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(sel->repo, CDB_METRICS_TAG_VALUE_MAX, &repo_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(sel->role, CDB_METRICS_TAG_VALUE_MAX, &role_len)) != CDB_OK)
        return s;
    build_tags(tags, sel->run, run_len, sel->repo, repo_len, sel->role, role_len);

    ctx.rows = rows;
    ctx.rows_cap = rows_cap;
    ctx.n = &n;
    ctx.by_phase = 1;
    ctx.fixed_key = NULL;
    ctx.fixed_key_len = 0;
    s = scan_series(db, store, name, name_len, tags, 3, from, to, scan_buf, scan_cap, sum_fold,
                    &ctx);
    if (s != CDB_OK)
        return s; /* *n_rows stays 0: no partial result */
    if ((s = finalize_rows(rows, n)) != CDB_OK)
        return s;
    *n_rows = n;
    return CDB_OK;
}

cdb_status cdb_metrics_cost_sum_by_run(cdb_db *db, uint64_t store, int metric, const char *repo,
                                       const char *role, const char *const *runs, size_t nruns,
                                       int64_t from, int64_t to, uint8_t *scan_buf, size_t scan_cap,
                                       cdb_metrics_sum_row *rows, size_t rows_cap, size_t *n_rows)
{
    const char *name;
    size_t name_len, repo_len, role_len, n = 0, ri;
    cdb_status s;

    if (db == NULL || repo == NULL || role == NULL || scan_buf == NULL || rows == NULL
        || n_rows == NULL || (runs == NULL && nruns))
        return CDB_E_INVALID_ARG;
    *n_rows = 0;
    if ((s = series_name_for(metric, &name, &name_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(repo, CDB_METRICS_TAG_VALUE_MAX, &repo_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(role, CDB_METRICS_TAG_VALUE_MAX, &role_len)) != CDB_OK)
        return s;

    for (ri = 0; ri < nruns; ri++) {
        cdb_ts_tag tags[3];
        sum_ctx ctx;
        size_t run_len;
        if ((s = bounded_len(runs[ri], CDB_METRICS_TAG_VALUE_MAX, &run_len)) != CDB_OK)
            return s;
        build_tags(tags, runs[ri], run_len, repo, repo_len, role, role_len);
        ctx.rows = rows;
        ctx.rows_cap = rows_cap;
        ctx.n = &n;
        ctx.by_phase = 0;
        ctx.fixed_key = runs[ri];
        ctx.fixed_key_len = run_len;
        s = scan_series(db, store, name, name_len, tags, 3, from, to, scan_buf, scan_cap, sum_fold,
                        &ctx);
        if (s != CDB_OK)
            return s;
    }
    if ((s = finalize_rows(rows, n)) != CDB_OK)
        return s;
    *n_rows = n;
    return CDB_OK;
}

/* Context for the drill-down scan. */
typedef struct scan_ctx {
    cdb_metrics_point *out;
    size_t out_cap;
    size_t n;
} scan_ctx;

static cdb_status scan_emit(void *vctx, int64_t ts, const cdb_value *obj, cdb_byte_order order)
{
    scan_ctx *c = (scan_ctx *)vctx;
    cdb_metrics_point *p;
    const uint8_t *u = NULL;
    uint64_t scale = 0;
    size_t ulen = 0;
    cdb_status s;

    if (c->n >= c->out_cap)
        return CDB_E_BUFFER_TOO_SMALL;
    p = &c->out[c->n];
    memset(p, 0, sizeof *p);
    p->ts = ts;
    if ((s = copy_string(obj, order, CDB_METRICS_FIELD_PHASE, p->phase, sizeof p->phase,
                         &p->phase_len))
        != CDB_OK)
        return s;
    if ((s = copy_string(obj, order, CDB_METRICS_FIELD_STEP, p->step, sizeof p->step, &p->step_len))
        != CDB_OK)
        return s;
    if ((s = get_decimal(obj, order, CDB_METRICS_FIELD_VALUE, &scale, &u, &ulen)) != CDB_OK)
        return s;
    if (ulen > CDB_DEC_EMIT_MAX)
        return CDB_E_BUFFER_TOO_SMALL;
    p->value_scale = scale;
    if (ulen)
        memcpy(p->value_unscaled_be, u, ulen);
    p->value_len = ulen;
    c->n++;
    return CDB_OK;
}

cdb_status cdb_metrics_cost_scan(cdb_db *db, uint64_t store, const cdb_metrics_selector *sel,
                                 int64_t from, int64_t to, uint8_t *scan_buf, size_t scan_cap,
                                 cdb_metrics_point *out, size_t out_cap, size_t *n_out)
{
    const char *name;
    size_t name_len, run_len, repo_len, role_len;
    cdb_ts_tag tags[3];
    scan_ctx ctx;
    cdb_status s;

    if (db == NULL || sel == NULL || scan_buf == NULL || out == NULL || n_out == NULL)
        return CDB_E_INVALID_ARG;
    *n_out = 0;
    if ((s = series_name_for(sel->metric, &name, &name_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(sel->run, CDB_METRICS_TAG_VALUE_MAX, &run_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(sel->repo, CDB_METRICS_TAG_VALUE_MAX, &repo_len)) != CDB_OK)
        return s;
    if ((s = bounded_len(sel->role, CDB_METRICS_TAG_VALUE_MAX, &role_len)) != CDB_OK)
        return s;
    build_tags(tags, sel->run, run_len, sel->repo, repo_len, sel->role, role_len);

    ctx.out = out;
    ctx.out_cap = out_cap;
    ctx.n = 0;
    s = scan_series(db, store, name, name_len, tags, 3, from, to, scan_buf, scan_cap, scan_emit,
                    &ctx);
    if (s != CDB_OK)
        return s; /* *n_out stays 0: no partial emit */
    *n_out = ctx.n;
    return CDB_OK;
}
