/* Adversarial + convention tests for the metrics-spine Cost engine model
 * (cdb_metrics, ADR-0014 M1 / ADR-0015). This module stores and reads
 * untrusted-shaped data, so it ships adversarial tests per the standing
 * requirement: record/scan round-trip, byte-exact decimal SUMs, group-by phase
 * and run, the series-name/tag/field-id convention, the cardinality guarantee,
 * fail-closed validation on BOTH the write and read paths, structural
 * tenant/store isolation, half-open time-range selection, and exact decimal
 * arithmetic over negative and mixed-scale values. The chaos red->green proof
 * lives in tests/test_cdb_metrics_chaos.sh (a dedicated -DCDB_METRICS_CHAOS
 * build makes these exactness/convention assertions FAIL).
 *
 * Hermetic: an in-memory fault environment, fixed synthetic inputs, no clock or
 * network. Every expected decimal SUM is checked EITHER byte-for-byte against a
 * hand-derived canonical value OR against an INDEPENDENT cdb_decimal_agg
 * reference fold, so "exact" means exact, not approximate. */

#include <stdint.h>
#include <string.h>

#include "unity.h"
#include "combolite/cdb_value.h"
#include "cdb_decimal_agg.h"
#include "cdb_doc.h"
#include "cdb_faultenv.h"
#include "cdb_metrics.h"
#include "cdb_ts.h"

#define FCAP (1536u * 1024u)
#define PAGE_LOG2 10u
#define PAGE (1u << PAGE_LOG2)
#define NODES 16u

static uint8_t env_arena[CDB_FAULTENV_MAX_FILES * 3u * FCAP];
static cdb_fault_record env_records[CDB_FAULTENV_MAX_FILES * 8192u];
static cdb_faultenv fe;
static cdb_env env;

static uint8_t arena[NODES * 2u * PAGE + 2u * PAGE];
static cdb_pager_node nodes[NODES];
static cdb_free_extent free_list[4096];
static uint8_t record_buf[2u * PAGE];
static uint8_t cat_work[24u * 1024u];
static cdb_index_entry cat_entries[512];
static uint8_t cat_page[PAGE];
static uint8_t doc_buffers[8u * PAGE];
static uint8_t ts_buffers[3u * PAGE];
static uint8_t ts_work[(CDB_TS_BLOCK_MAX_POINTS + 1u) * sizeof(cdb_ts_point)];
static cdb_db_config cfg;
static cdb_db db;

/* Shared caller buffers (no heap). */
static uint8_t work[CDB_METRICS_RECORD_WORK_MIN];
static uint8_t scan_buf[8u * PAGE];
static cdb_metrics_sum_row sum_rows[16];
static cdb_metrics_point points[64];

static void init_env(void)
{
    cdb_faultenv_config c;
    c.arena = env_arena;
    c.file_capacity = FCAP;
    c.records = env_records;
    c.records_per_file = 8192;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_faultenv_init(&fe, &c, &env));
}

void setUp(void)
{
    init_env();
    memset(&cfg, 0, sizeof cfg);
    cfg.max_open = 0;
    cfg.pager.arena = arena;
    cfg.pager.arena_size = sizeof arena;
    cfg.pager.nodes = nodes;
    cfg.pager.node_cap = NODES;
    cfg.pager.free_list = free_list;
    cfg.pager.free_cap = sizeof free_list / sizeof free_list[0];
    cfg.record_buf = record_buf;
    cfg.record_buf_size = sizeof record_buf;
    cfg.catalog_work.bytes = cat_work;
    cfg.catalog_work.bytes_size = sizeof cat_work;
    cfg.catalog_work.entries = cat_entries;
    cfg.catalog_work.entries_cap = 512;
    cfg.catalog_page = cat_page;
    cfg.doc_buffers = doc_buffers;
    cfg.ts_buffers = ts_buffers;
    cfg.ts_work = ts_work;
    cfg.ts_work_size = sizeof ts_work;
    cfg.durability = CDB_DURABILITY_FULL;
}

void tearDown(void)
{
}

static cdb_status open_db(void)
{
    cdb_header h;
    memset(&h, 0, sizeof h);
    h.order = CDB_ORDER_LITTLE;
    h.layout_flags = CDB_LAYOUT_ADDR64;
    h.default_page_log2 = (uint8_t)PAGE_LOG2;
    memset(h.db_id, 0x7E, sizeof h.db_id);
    return cdb_db_open(&db, &env, "t", &cfg, &h);
}

/* Records one Cost sample (its own transaction), asserting success. */
static void rec(uint64_t store, int metric, const char *run, const char *repo, const char *role,
                const char *phase, const char *step, uint64_t scale, const uint8_t *u, size_t ulen,
                int64_t ts)
{
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_metrics_record_cost(&db, store, metric, run, repo, role, phase, step,
                                                  scale, u, ulen, ts, work, sizeof work));
}

/* Counts every series in a store (committed view). */
static size_t count_series(uint64_t store)
{
    uint8_t cursor[512];
    size_t cursor_len = 0, total = 0, n;
    cdb_ts_entry ents[64];
    uint8_t kbuf[4096];
    do {
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_list(&db, store, cursor, sizeof cursor, &cursor_len,
                                                  ents, 64, kbuf, sizeof kbuf, &n));
        total += n;
    } while (cursor_len != 0);
    return total;
}

static cdb_metrics_selector sel_of(int metric, const char *run, const char *repo, const char *role)
{
    cdb_metrics_selector s;
    s.metric = metric;
    s.run = run;
    s.repo = repo;
    s.role = role;
    return s;
}

/* Scale-2 money unscaled bytes used across the tests. */
static const uint8_t U10[1] = {0x0A};    /* 0.10            */
static const uint8_t U20[1] = {0x14};    /* 0.20            */
static const uint8_t U70[1] = {0x46};    /* 0.70 (also 70)  */
static const uint8_t U01[1] = {0x01};    /* 0.01 / 0.1 (s1) */
static const uint8_t U02[1] = {0x02};    /* 0.02            */
static const uint8_t UNEG10[1] = {0xF6}; /* -0.10 (two's complement, scale 2) */

/* AC1: record N points across phases/steps; scan reads every one back exactly. */
static void test_record_scan_roundtrip(void)
{
    uint64_t store;
    size_t n = 0;
    cdb_metrics_selector sel;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));

    rec(store, CDB_METRIC_COST_USD, "run1", "acme/web", "planner", "plan", "s0", 2, U10, 1, 10);
    rec(store, CDB_METRIC_COST_USD, "run1", "acme/web", "planner", "build", "s1", 2, U20, 1, 20);
    rec(store, CDB_METRIC_COST_USD, "run1", "acme/web", "planner", "test", "s2", 2, U70, 1, 30);

    sel = sel_of(CDB_METRIC_COST_USD, "run1", "acme/web", "planner");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(3, n);

    TEST_ASSERT_EQUAL_INT64(10, points[0].ts);
    TEST_ASSERT_EQUAL_size_t(4, points[0].phase_len);
    TEST_ASSERT_EQUAL_MEMORY("plan", points[0].phase, 4);
    TEST_ASSERT_EQUAL_MEMORY("s0", points[0].step, points[0].step_len);
    TEST_ASSERT_EQUAL_UINT64(2, points[0].value_scale);
    TEST_ASSERT_EQUAL_size_t(1, points[0].value_len);
    TEST_ASSERT_EQUAL_MEMORY(U10, points[0].value_unscaled_be, 1);

    TEST_ASSERT_EQUAL_INT64(20, points[1].ts);
    TEST_ASSERT_EQUAL_MEMORY("build", points[1].phase, points[1].phase_len);
    TEST_ASSERT_EQUAL_MEMORY(U20, points[1].value_unscaled_be, 1);

    TEST_ASSERT_EQUAL_INT64(30, points[2].ts);
    TEST_ASSERT_EQUAL_MEMORY("test", points[2].phase, points[2].phase_len);
    TEST_ASSERT_EQUAL_MEMORY(U70, points[2].value_unscaled_be, 1);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC2: sum_by_phase returns the BYTE-EXACT decimal sum per phase for values
 * chosen to expose float error (0.10 + 0.20 = 0.30, not 0.30000000000000004). */
static void test_sum_by_phase_exact_decimal(void)
{
    uint64_t store;
    size_t n = 0;
    cdb_metrics_selector sel;
    const uint8_t want_p1[1] = {0x1E}; /* 0.30 */
    const uint8_t want_p2[1] = {0x03}; /* 0.03 */

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));

    /* phase p1: 0.10 + 0.20 = 0.30 ; phase p2: 0.01 * 3 = 0.03 */
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p1", "s", 2, U10, 1, 1);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p1", "s", 2, U20, 1, 2);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p2", "s", 2, U01, 1, 3);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p2", "s", 2, U01, 1, 4);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p2", "s", 2, U01, 1, 5);

    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN,
                                                                INT64_MAX, scan_buf,
                                                                sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(2, n);
    /* Rows are in first-seen order: p1 then p2. */
    TEST_ASSERT_EQUAL_MEMORY("p1", sum_rows[0].key, sum_rows[0].key_len);
    TEST_ASSERT_EQUAL_UINT64(2, sum_rows[0].value_scale);
    TEST_ASSERT_EQUAL_size_t(1, sum_rows[0].value_len);
    TEST_ASSERT_EQUAL_MEMORY(want_p1, sum_rows[0].value_unscaled_be, 1);

    TEST_ASSERT_EQUAL_MEMORY("p2", sum_rows[1].key, sum_rows[1].key_len);
    TEST_ASSERT_EQUAL_UINT64(2, sum_rows[1].value_scale);
    TEST_ASSERT_EQUAL_size_t(1, sum_rows[1].value_len);
    TEST_ASSERT_EQUAL_MEMORY(want_p2, sum_rows[1].value_unscaled_be, 1);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC3: 3 phases x 2 runs; by_phase groups by phase, by_run groups by run. */
static void test_group_by_phase_and_run(void)
{
    uint64_t store;
    size_t n = 0;
    cdb_metrics_selector sel;
    const char *const runs[2] = {"runA", "runB"};
    const uint8_t want_a[1] = {0x1F}; /* runA all phases: 0.10+0.20+0.01 = 0.31 */
    const uint8_t want_b[1] = {0x46}; /* runB: 0.70                            */

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));

    /* runA across three phases; runB one phase. */
    rec(store, CDB_METRIC_COST_USD, "runA", "repo", "role", "a", "s", 2, U10, 1, 1);
    rec(store, CDB_METRIC_COST_USD, "runA", "repo", "role", "b", "s", 2, U20, 1, 2);
    rec(store, CDB_METRIC_COST_USD, "runA", "repo", "role", "c", "s", 2, U01, 1, 3);
    rec(store, CDB_METRIC_COST_USD, "runB", "repo", "role", "a", "s", 2, U70, 1, 4);

    /* by_phase for runA: three phases, each its own sum. */
    sel = sel_of(CDB_METRIC_COST_USD, "runA", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN,
                                                                INT64_MAX, scan_buf,
                                                                sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(3, n);
    TEST_ASSERT_EQUAL_MEMORY("a", sum_rows[0].key, 1);
    TEST_ASSERT_EQUAL_MEMORY(U10, sum_rows[0].value_unscaled_be, 1);
    TEST_ASSERT_EQUAL_MEMORY("b", sum_rows[1].key, 1);
    TEST_ASSERT_EQUAL_MEMORY(U20, sum_rows[1].value_unscaled_be, 1);
    TEST_ASSERT_EQUAL_MEMORY("c", sum_rows[2].key, 1);
    TEST_ASSERT_EQUAL_MEMORY(U01, sum_rows[2].value_unscaled_be, 1);

    /* by_run across {runA, runB}: runA = 0.31, runB = 0.70. */
    n = 0;
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_metrics_cost_sum_by_run(&db, store, CDB_METRIC_COST_USD, "repo",
                                                      "role", runs, 2, INT64_MIN, INT64_MAX,
                                                      scan_buf, sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(2, n);
    TEST_ASSERT_EQUAL_MEMORY("runA", sum_rows[0].key, sum_rows[0].key_len);
    TEST_ASSERT_EQUAL_UINT64(2, sum_rows[0].value_scale);
    TEST_ASSERT_EQUAL_MEMORY(want_a, sum_rows[0].value_unscaled_be, 1);
    TEST_ASSERT_EQUAL_MEMORY("runB", sum_rows[1].key, sum_rows[1].key_len);
    TEST_ASSERT_EQUAL_MEMORY(want_b, sum_rows[1].value_unscaled_be, 1);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC4: the series are created under exactly "g/cost/tokens" / "g/cost/usd" with
 * the tag set {run,repo,role}; the lookup is order-independent (tags sorted by
 * key internally), and a wrong name or tag value does not resolve. */
static void test_series_name_and_tags_convention(void)
{
    uint64_t store, series = 0;
    int created = 0;
    cdb_ts_tag t_order1[3], t_order2[3];

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_TOKENS, "run1", "acme", "coder", "build", "s", 0, U70, 1, 1);
    rec(store, CDB_METRIC_COST_USD, "run1", "acme", "coder", "build", "s", 2, U10, 1, 2);

    /* Exactly the two convention series names resolve. */
    t_order1[0].key = CDB_METRICS_TAG_RUN;
    t_order1[0].key_len = 3;
    t_order1[0].value = "run1";
    t_order1[0].value_len = 4;
    t_order1[1].key = CDB_METRICS_TAG_REPO;
    t_order1[1].key_len = 4;
    t_order1[1].value = "acme";
    t_order1[1].value_len = 4;
    t_order1[2].key = CDB_METRICS_TAG_ROLE;
    t_order1[2].key_len = 4;
    t_order1[2].value = "coder";
    t_order1[2].value_len = 5;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_series(&db, store, CDB_METRICS_SERIES_COST_TOKENS,
                                                strlen(CDB_METRICS_SERIES_COST_TOKENS), t_order1, 3,
                                                NULL, &series, &created));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_series(&db, store, CDB_METRICS_SERIES_COST_USD,
                                                strlen(CDB_METRICS_SERIES_COST_USD), t_order1, 3,
                                                NULL, &series, &created));

    /* Tag order is immaterial (keys sorted internally): same series resolves. */
    t_order2[0] = t_order1[2]; /* role */
    t_order2[1] = t_order1[0]; /* run  */
    t_order2[2] = t_order1[1]; /* repo */
    {
        uint64_t s2 = 0;
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_series(&db, store, CDB_METRICS_SERIES_COST_USD,
                                                    strlen(CDB_METRICS_SERIES_COST_USD), t_order2,
                                                    3, NULL, &s2, &created));
    }

    /* A wrong tag value does not resolve (isolation/selection by tag). */
    t_order1[0].value = "runZ";
    TEST_ASSERT_EQUAL_INT(CDB_E_NOT_FOUND, cdb_ts_series(&db, store, CDB_METRICS_SERIES_COST_USD,
                                                         strlen(CDB_METRICS_SERIES_COST_USD),
                                                         t_order1, 3, NULL, &series, &created));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC5: phase/step are payload fields, so recording across many phases/steps for
 * a fixed (metric,run,repo,role) yields exactly ONE series; the store's series
 * count equals runs x metrics and does NOT grow with phases or steps. */
static void test_cardinality_phase_step_are_payload(void)
{
    uint64_t store;
    int i;
    char phase[16], step[16];

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));

    /* 20 distinct phases/steps, one (usd, run1, repo, role) tuple -> 1 series. */
    for (i = 0; i < 20; i++) {
        phase[0] = 'p';
        phase[1] = (char)('a' + i);
        phase[2] = '\0';
        step[0] = 's';
        step[1] = (char)('a' + i);
        step[2] = '\0';
        rec(store, CDB_METRIC_COST_USD, "run1", "repo", "role", phase, step, 2, U01, 1, i + 1);
    }
    TEST_ASSERT_EQUAL_size_t(1, count_series(store));

    /* A second run and the tokens meter: count = runs(2) x metrics(2) = ... but
     * only the tuples actually recorded exist. Record run2/usd and run1/tokens. */
    rec(store, CDB_METRIC_COST_USD, "run2", "repo", "role", "pa", "sa", 2, U01, 1, 100);
    rec(store, CDB_METRIC_COST_TOKENS, "run1", "repo", "role", "pa", "sa", 0, U70, 1, 101);
    rec(store, CDB_METRIC_COST_TOKENS, "run2", "repo", "role", "pb", "sb", 0, U70, 1, 102);
    /* 4 tuples = {run1,run2} x {usd,tokens}; still invariant to phases/steps. */
    TEST_ASSERT_EQUAL_size_t(4, count_series(store));

    /* More phases on an existing tuple: still 4 series. */
    rec(store, CDB_METRIC_COST_USD, "run1", "repo", "role", "pz", "sz", 2, U01, 1, 200);
    TEST_ASSERT_EQUAL_size_t(4, count_series(store));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC6/AC9: the value path is DECIMAL end to end (no float), and the created
 * series reuses the engine's def (3 fields: phase/step STRING, value DECIMAL at
 * the header field IDs) — no new format. The aggregate equals an independent
 * cdb_decimal_agg reference sum exactly. */
static void test_decimal_value_path_and_def(void)
{
    uint64_t store, series = 0;
    int created = 0;
    size_t n = 0;
    cdb_metrics_selector sel;
    cdb_ts_def def;
    cdb_decimal_agg ref;
    uint64_t ref_scale = 0;
    uint8_t ref_out[CDB_DEC_EMIT_MAX];
    size_t ref_len = 0;
    cdb_ts_tag tags[3];

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, U10, 1, 1);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, U20, 1, 2);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, U70, 1, 3);

    /* Independent reference sum via cdb_decimal_agg: 0.10+0.20+0.70 = 1.00. */
    cdb_decimal_agg_reset(&ref);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_decimal_agg_add(&ref, 2, U10, 1));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_decimal_agg_add(&ref, 2, U20, 1));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_decimal_agg_add(&ref, 2, U70, 1));
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_decimal_agg_sum(&ref, &ref_scale, ref_out, sizeof ref_out, &ref_len));

    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN,
                                                                INT64_MAX, scan_buf,
                                                                sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_UINT64(ref_scale, sum_rows[0].value_scale);
    TEST_ASSERT_EQUAL_size_t(ref_len, sum_rows[0].value_len);
    TEST_ASSERT_EQUAL_MEMORY(ref_out, sum_rows[0].value_unscaled_be, ref_len);

    /* AC9: the on-disk series def is the engine's own, unchanged shape. */
    tags[0].key = CDB_METRICS_TAG_RUN;
    tags[0].key_len = 3;
    tags[0].value = "r";
    tags[0].value_len = 1;
    tags[1].key = CDB_METRICS_TAG_REPO;
    tags[1].key_len = 4;
    tags[1].value = "repo";
    tags[1].value_len = 4;
    tags[2].key = CDB_METRICS_TAG_ROLE;
    tags[2].key_len = 4;
    tags[2].value = "role";
    tags[2].value_len = 4;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_series(&db, store, CDB_METRICS_SERIES_COST_USD,
                                                strlen(CDB_METRICS_SERIES_COST_USD), tags, 3, NULL,
                                                &series, &created));
    memset(&def, 0, sizeof def);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_describe(&db, store, series, &def));
    TEST_ASSERT_EQUAL_UINT16(3, def.nfields);
    TEST_ASSERT_EQUAL_UINT64(CDB_METRICS_FIELD_PHASE, def.fields[0].id);
    TEST_ASSERT_EQUAL_INT(CDB_TYPE_STRING, def.fields[0].type);
    TEST_ASSERT_EQUAL_UINT64(CDB_METRICS_FIELD_STEP, def.fields[1].id);
    TEST_ASSERT_EQUAL_INT(CDB_TYPE_STRING, def.fields[1].type);
    TEST_ASSERT_EQUAL_UINT64(CDB_METRICS_FIELD_VALUE, def.fields[2].id);
    TEST_ASSERT_EQUAL_INT(CDB_TYPE_DECIMAL, def.fields[2].type);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* Records inside a caller-owned transaction (joins it, no inner commit). */
static void test_record_in_caller_tx(void)
{
    uint64_t store;
    size_t n = 0;
    cdb_metrics_selector sel;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_FULL));
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, U10, 1, 1);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, U20, 1, 2);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));

    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(2, n);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC7: fail-closed on every invalid record argument; nothing written, no overflow. */
static void test_fail_closed_invalid_args(void)
{
    uint64_t store;
    size_t n = 123;
    char big[256];
    cdb_metrics_selector sel;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));

    memset(big, 'a', sizeof big);
    big[sizeof big - 1] = '\0'; /* 255 chars, over CDB_METRICS_TAG_VALUE_MAX */

    /* Unknown metric. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, 999, "r", "repo", "role", "p", "s", 2,
                                                  U10, 1, 1, work, sizeof work));
    /* NULL required fields. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, NULL, "repo",
                                                  "role", "p", "s", 2, U10, 1, 1, work,
                                                  sizeof work));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_metrics_record_cost(
                                                 &db, store, CDB_METRIC_COST_USD, "r", NULL, "role",
                                                 "p", "s", 2, U10, 1, 1, work, sizeof work));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  NULL, "p", "s", 2, U10, 1, 1, work, sizeof work));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", NULL, "s", 2, U10, 1, 1, work,
                                                  sizeof work));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", "p", NULL, 2, U10, 1, 1, work,
                                                  sizeof work));
    /* NULL db. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(NULL, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", "p", "s", 2, U10, 1, 1, work,
                                                  sizeof work));
    /* NULL work buffer. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", "p", "s", 2, U10, 1, 1, NULL,
                                                  sizeof work));
    /* NULL value pointer / bad value length. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", "p", "s", 2, NULL, 1, 1, work,
                                                  sizeof work));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", "p", "s", 2, U10, 0, 1, work,
                                                  sizeof work));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", "p", "s", 2, U10, CDB_DEC_MAX_BYTES + 1u,
                                                  1, work, sizeof work));
    /* Oversize tag and oversize phase. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, big, "repo",
                                                  "role", "p", "s", 2, U10, 1, 1, work,
                                                  sizeof work));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", big, "s", 2, U10, 1, 1, work,
                                                  sizeof work));
    /* Oversize step. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", "p", big, 2, U10, 1, 1, work,
                                                  sizeof work));
    /* Work buffer too small to encode the point. */
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL,
                          cdb_metrics_record_cost(&db, store, CDB_METRIC_COST_USD, "r", "repo",
                                                  "role", "p", "s", 2, U10, 1, 1, work, 4));

    /* Nothing was written by any rejected call. */
    TEST_ASSERT_EQUAL_size_t(0, count_series(store));
    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(0, n);

    /* A missing series aggregates/scans to zero, not an error. */
    n = 7;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN,
                                                                INT64_MAX, scan_buf,
                                                                sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(0, n);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC7 (reads): too-small output buffers fail closed with no partial result. */
static void test_fail_closed_small_output(void)
{
    uint64_t store;
    size_t n = 5;
    cdb_metrics_selector sel;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p1", "s", 2, U10, 1, 1);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p2", "s", 2, U20, 1, 2);
    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");

    /* Two distinct phases but only room for one group. */
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, cdb_metrics_cost_sum_by_phase(
                                                      &db, store, &sel, INT64_MIN, INT64_MAX,
                                                      scan_buf, sizeof scan_buf, sum_rows, 1, &n));
    TEST_ASSERT_EQUAL_size_t(0, n);

    /* Two points but room for one. */
    n = 5;
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL,
                          cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX, scan_buf,
                                                sizeof scan_buf, points, 1, &n));
    TEST_ASSERT_EQUAL_size_t(0, n);

    /* A scan buffer too small to hold even one encoded point fails closed. */
    n = 5;
    {
        uint8_t tiny[8];
        TEST_ASSERT_NOT_EQUAL(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX,
                                                            tiny, sizeof tiny, points, 64, &n));
    }

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* ----------------------------------------------------- QA: added adversarial +
 * abuse coverage beyond the implementation's own suite. */

/* The tokens meter writes to exactly "g/cost/tokens" (its own series, distinct
 * from usd) and round-trips a scale-0 integer token count exactly. */
static void test_tokens_meter_roundtrip(void)
{
    uint64_t store, series = 0;
    int created = 0;
    size_t n = 0;
    cdb_metrics_selector sel;
    cdb_ts_tag tags[3];

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_TOKENS, "run1", "repo", "role", "plan", "s0", 0, U70, 1, 10);

    sel = sel_of(CDB_METRIC_COST_TOKENS, "run1", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_UINT64(0, points[0].value_scale); /* integer tokens, scale 0 */
    TEST_ASSERT_EQUAL_size_t(1, points[0].value_len);
    TEST_ASSERT_EQUAL_MEMORY(U70, points[0].value_unscaled_be, 1);

    /* The series exists under the exact tokens name; the usd name does NOT. */
    tags[0].key = CDB_METRICS_TAG_RUN;
    tags[0].key_len = 3;
    tags[0].value = "run1";
    tags[0].value_len = 4;
    tags[1].key = CDB_METRICS_TAG_REPO;
    tags[1].key_len = 4;
    tags[1].value = "repo";
    tags[1].value_len = 4;
    tags[2].key = CDB_METRICS_TAG_ROLE;
    tags[2].key_len = 4;
    tags[2].value = "role";
    tags[2].value_len = 4;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_series(&db, store, CDB_METRICS_SERIES_COST_TOKENS,
                                                strlen(CDB_METRICS_SERIES_COST_TOKENS), tags, 3,
                                                NULL, &series, &created));
    TEST_ASSERT_EQUAL_INT(CDB_E_NOT_FOUND,
                          cdb_ts_series(&db, store, CDB_METRICS_SERIES_COST_USD,
                                        strlen(CDB_METRICS_SERIES_COST_USD), tags, 3, NULL, &series,
                                        &created));
    TEST_ASSERT_EQUAL_size_t(1, count_series(store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* The metric enum selects the series: usd and tokens recorded for the SAME
 * {run,repo,role} land in separate series, and an aggregate for one meter never
 * folds in the other meter's value. */
static void test_metric_selects_series(void)
{
    uint64_t store;
    size_t n = 0;
    cdb_metrics_selector sel;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, U10, 1, 1);
    rec(store, CDB_METRIC_COST_TOKENS, "r", "repo", "role", "p", "s", 0, U70, 1, 2);
    TEST_ASSERT_EQUAL_size_t(2, count_series(store)); /* two meters -> two series */

    /* usd sees only 0.10 (scale 2). */
    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN,
                                                                INT64_MAX, scan_buf,
                                                                sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_UINT64(2, sum_rows[0].value_scale);
    TEST_ASSERT_EQUAL_MEMORY(U10, sum_rows[0].value_unscaled_be, 1);

    /* tokens sees only 70 (scale 0). */
    n = 0;
    sel = sel_of(CDB_METRIC_COST_TOKENS, "r", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN,
                                                                INT64_MAX, scan_buf,
                                                                sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_UINT64(0, sum_rows[0].value_scale);
    TEST_ASSERT_EQUAL_MEMORY(U70, sum_rows[0].value_unscaled_be, 1);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* The [from, to) range is half-open: a point exactly at `to` is excluded, a
 * point exactly at `from` is included. Both scan and aggregate honor it. */
static void test_time_range_half_open(void)
{
    uint64_t store;
    size_t n = 0;
    cdb_metrics_selector sel;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "a", "s", 2, U10, 1, 10);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "b", "s", 2, U20, 1, 20);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "c", "s", 2, U70, 1, 30);
    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");

    /* [15,25): only ts 20 (phase b). */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, 15, 25, scan_buf,
                                                        sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_INT64(20, points[0].ts);
    TEST_ASSERT_EQUAL_MEMORY("b", points[0].phase, 1);

    /* [20,30): from inclusive, to exclusive -> only ts 20. */
    n = 0;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, 20, 30, scan_buf,
                                                        sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_INT64(20, points[0].ts);

    /* [10,30): ts 10 and 20, not 30. */
    n = 0;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, 10, 30, scan_buf,
                                                        sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(2, n);
    TEST_ASSERT_EQUAL_INT64(10, points[0].ts);
    TEST_ASSERT_EQUAL_INT64(20, points[1].ts);

    /* The aggregate honors the window too: [15,25) -> only phase b. */
    n = 0;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, store, &sel, 15, 25, scan_buf,
                                                                sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_MEMORY("b", sum_rows[0].key, 1);
    TEST_ASSERT_EQUAL_MEMORY(U20, sum_rows[0].value_unscaled_be, 1);

    /* An empty window [100,200) -> zero, not an error. */
    n = 9;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, 100, 200, scan_buf,
                                                        sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(0, n);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* Exactness over a NEGATIVE decimal (a refund / correction): 0.10 + 0.20 +
 * (-0.10) = 0.20, byte-exact, checked against an independent agg reference. */
static void test_negative_decimal_exact(void)
{
    uint64_t store;
    size_t n = 0;
    cdb_metrics_selector sel;
    cdb_decimal_agg ref;
    uint64_t ref_scale = 0;
    uint8_t ref_out[CDB_DEC_EMIT_MAX];
    size_t ref_len = 0;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, U10, 1, 1);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, U20, 1, 2);
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, UNEG10, 1, 3);

    cdb_decimal_agg_reset(&ref);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_decimal_agg_add(&ref, 2, U10, 1));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_decimal_agg_add(&ref, 2, U20, 1));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_decimal_agg_add(&ref, 2, UNEG10, 1));
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_decimal_agg_sum(&ref, &ref_scale, ref_out, sizeof ref_out, &ref_len));

    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN,
                                                                INT64_MAX, scan_buf,
                                                                sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_UINT64(ref_scale, sum_rows[0].value_scale);
    TEST_ASSERT_EQUAL_size_t(ref_len, sum_rows[0].value_len);
    TEST_ASSERT_EQUAL_MEMORY(ref_out, sum_rows[0].value_unscaled_be, ref_len);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* Exactness across MIXED input scales: 0.1 (scale 1) + 0.02 (scale 2) = 0.12.
 * The aggregate must scale-align exactly (not drop or truncate precision),
 * matched against an independent agg reference fold. */
static void test_mixed_scale_exact(void)
{
    uint64_t store;
    size_t n = 0;
    cdb_metrics_selector sel;
    cdb_decimal_agg ref;
    uint64_t ref_scale = 0;
    uint8_t ref_out[CDB_DEC_EMIT_MAX];
    size_t ref_len = 0;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 1, U01, 1, 1); /* 0.1  */
    rec(store, CDB_METRIC_COST_USD, "r", "repo", "role", "p", "s", 2, U02, 1, 2); /* 0.02 */

    cdb_decimal_agg_reset(&ref);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_decimal_agg_add(&ref, 1, U01, 1));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_decimal_agg_add(&ref, 2, U02, 1));
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_decimal_agg_sum(&ref, &ref_scale, ref_out, sizeof ref_out, &ref_len));

    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN,
                                                                INT64_MAX, scan_buf,
                                                                sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_UINT64(ref_scale, sum_rows[0].value_scale);
    TEST_ASSERT_EQUAL_size_t(ref_len, sum_rows[0].value_len);
    TEST_ASSERT_EQUAL_MEMORY(ref_out, sum_rows[0].value_unscaled_be, ref_len);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* Structural tenant isolation (ADR-0015 D7): the store IS the tenant boundary.
 * Data recorded under store A with identical {run,repo,role} tags is NEVER
 * visible from store B — the module reads neither tenant nor cross-store data
 * from any tag/payload; the store parameter alone selects the enclave. */
static void test_store_tenant_isolation(void)
{
    uint64_t storeA, storeB;
    size_t n = 0;
    cdb_metrics_selector sel;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cA", 2, CDB_TS_LATE_ACCEPT, 0, &storeA));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cB", 2, CDB_TS_LATE_ACCEPT, 0, &storeB));
    TEST_ASSERT_TRUE(storeA != storeB);

    /* Same tag tuple in BOTH tenants, different values. */
    rec(storeA, CDB_METRIC_COST_USD, "run1", "repo", "role", "p", "s", 2, U10, 1, 1);
    rec(storeB, CDB_METRIC_COST_USD, "run1", "repo", "role", "p", "s", 2, U70, 1, 1);

    sel = sel_of(CDB_METRIC_COST_USD, "run1", "repo", "role");

    /* Each store sees only its own single series and its own value. */
    TEST_ASSERT_EQUAL_size_t(1, count_series(storeA));
    TEST_ASSERT_EQUAL_size_t(1, count_series(storeB));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, storeA, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_MEMORY(U10, points[0].value_unscaled_be, 1); /* A's value only */

    n = 0;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, storeB, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_MEMORY(U70, points[0].value_unscaled_be, 1); /* B's value only */

    /* An unrelated third tenant with no data scans/aggregates to zero. */
    {
        uint64_t storeC;
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cC", 2, CDB_TS_LATE_ACCEPT, 0, &storeC));
        n = 3;
        TEST_ASSERT_EQUAL_INT(CDB_OK,
                              cdb_metrics_cost_scan(&db, storeC, &sel, INT64_MIN, INT64_MAX,
                                                    scan_buf, sizeof scan_buf, points, 64, &n));
        TEST_ASSERT_EQUAL_size_t(0, n);
        n = 3;
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_sum_by_phase(&db, storeC, &sel, INT64_MIN,
                                                                    INT64_MAX, scan_buf,
                                                                    sizeof scan_buf, sum_rows, 16,
                                                                    &n));
        TEST_ASSERT_EQUAL_size_t(0, n);
    }

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* A single series is selected by its {run,repo,role} tags: a drill-down scan of
 * runA never returns runB's points (tag selection, not payload). */
static void test_cross_run_series_selection(void)
{
    uint64_t store;
    size_t n = 0;
    cdb_metrics_selector sel;

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_USD, "runA", "repo", "role", "a", "s", 2, U10, 1, 1);
    rec(store, CDB_METRIC_COST_USD, "runB", "repo", "role", "b", "s", 2, U20, 1, 2);
    TEST_ASSERT_EQUAL_size_t(2, count_series(store));

    sel = sel_of(CDB_METRIC_COST_USD, "runA", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_MEMORY("a", points[0].phase, 1);
    TEST_ASSERT_EQUAL_MEMORY(U10, points[0].value_unscaled_be, 1);

    n = 0;
    sel = sel_of(CDB_METRIC_COST_USD, "runB", "repo", "role");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_MEMORY("b", points[0].phase, 1);
    TEST_ASSERT_EQUAL_MEMORY(U20, points[0].value_unscaled_be, 1);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* by_run over a run set that includes a MISSING run: the absent series
 * contributes no row; present runs sum correctly and keep their order. */
static void test_sum_by_run_missing_run(void)
{
    uint64_t store;
    size_t n = 0;
    const char *const runs[3] = {"runA", "ghost", "runB"};

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    rec(store, CDB_METRIC_COST_USD, "runA", "repo", "role", "p", "s", 2, U10, 1, 1);
    rec(store, CDB_METRIC_COST_USD, "runB", "repo", "role", "p", "s", 2, U20, 1, 2);
    /* "ghost" is never recorded -> its series does not exist. */

    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_metrics_cost_sum_by_run(&db, store, CDB_METRIC_COST_USD, "repo",
                                                      "role", runs, 3, INT64_MIN, INT64_MAX,
                                                      scan_buf, sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(2, n); /* ghost omitted */
    TEST_ASSERT_EQUAL_MEMORY("runA", sum_rows[0].key, sum_rows[0].key_len);
    TEST_ASSERT_EQUAL_MEMORY(U10, sum_rows[0].value_unscaled_be, 1);
    TEST_ASSERT_EQUAL_MEMORY("runB", sum_rows[1].key, sum_rows[1].key_len);
    TEST_ASSERT_EQUAL_MEMORY(U20, sum_rows[1].value_unscaled_be, 1);

    /* An empty run set is valid and yields zero rows. */
    n = 9;
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_metrics_cost_sum_by_run(&db, store, CDB_METRIC_COST_USD, "repo",
                                                      "role", runs, 0, INT64_MIN, INT64_MAX,
                                                      scan_buf, sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_size_t(0, n);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* Read-path fail-closed: every read entry point rejects NULL/invalid arguments
 * with a typed error and never dereferences past a guard (ASan-clean). */
static void test_read_fail_closed_null_args(void)
{
    uint64_t store;
    size_t n = 5;
    cdb_metrics_selector sel;
    cdb_metrics_selector bad = sel_of(999, "r", "repo", "role"); /* unknown meter */
    const char *const runs[1] = {"r"};

    TEST_ASSERT_EQUAL_INT(CDB_OK, open_db());
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_ts_create(&db, "cost", 4, CDB_TS_LATE_ACCEPT, 0, &store));
    sel = sel_of(CDB_METRIC_COST_USD, "r", "repo", "role");

    /* scan: NULL db / selector / scan_buf / out / n_out, and unknown meter. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_scan(NULL, store, &sel, INT64_MIN, INT64_MAX, scan_buf,
                                                sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_scan(&db, store, NULL, INT64_MIN, INT64_MAX, scan_buf,
                                                sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX, NULL,
                                                sizeof scan_buf, points, 64, &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX, scan_buf,
                                                sizeof scan_buf, NULL, 64, &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_scan(&db, store, &sel, INT64_MIN, INT64_MAX, scan_buf,
                                                sizeof scan_buf, points, 64, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_scan(&db, store, &bad, INT64_MIN, INT64_MAX, scan_buf,
                                                sizeof scan_buf, points, 64, &n));

    /* sum_by_phase: NULL selector / rows / n_rows, and unknown meter. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_phase(&db, store, NULL, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, sum_rows, 16,
                                                        &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, NULL, 16, &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_phase(&db, store, &sel, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, sum_rows, 16,
                                                        NULL));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_phase(&db, store, &bad, INT64_MIN, INT64_MAX,
                                                        scan_buf, sizeof scan_buf, sum_rows, 16,
                                                        &n));

    /* sum_by_run: NULL repo / role / rows / n_rows, runs==NULL with nruns>0,
     * and unknown meter. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_run(&db, store, CDB_METRIC_COST_USD, NULL, "role",
                                                      runs, 1, INT64_MIN, INT64_MAX, scan_buf,
                                                      sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_run(&db, store, CDB_METRIC_COST_USD, "repo", NULL,
                                                      runs, 1, INT64_MIN, INT64_MAX, scan_buf,
                                                      sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_run(&db, store, CDB_METRIC_COST_USD, "repo",
                                                      "role", NULL, 1, INT64_MIN, INT64_MAX,
                                                      scan_buf, sizeof scan_buf, sum_rows, 16, &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_run(&db, store, CDB_METRIC_COST_USD, "repo",
                                                      "role", runs, 1, INT64_MIN, INT64_MAX,
                                                      scan_buf, sizeof scan_buf, NULL, 16, &n));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_run(&db, store, CDB_METRIC_COST_USD, "repo",
                                                      "role", runs, 1, INT64_MIN, INT64_MAX,
                                                      scan_buf, sizeof scan_buf, sum_rows, 16,
                                                      NULL));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_metrics_cost_sum_by_run(&db, store, 999, "repo", "role", runs, 1,
                                                      INT64_MIN, INT64_MAX, scan_buf,
                                                      sizeof scan_buf, sum_rows, 16, &n));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_record_scan_roundtrip);
    RUN_TEST(test_sum_by_phase_exact_decimal);
    RUN_TEST(test_group_by_phase_and_run);
    RUN_TEST(test_series_name_and_tags_convention);
    RUN_TEST(test_cardinality_phase_step_are_payload);
    RUN_TEST(test_decimal_value_path_and_def);
    RUN_TEST(test_record_in_caller_tx);
    RUN_TEST(test_fail_closed_invalid_args);
    RUN_TEST(test_fail_closed_small_output);
    /* QA-added adversarial + abuse coverage. */
    RUN_TEST(test_tokens_meter_roundtrip);
    RUN_TEST(test_metric_selects_series);
    RUN_TEST(test_time_range_half_open);
    RUN_TEST(test_negative_decimal_exact);
    RUN_TEST(test_mixed_scale_exact);
    RUN_TEST(test_store_tenant_isolation);
    RUN_TEST(test_cross_run_series_selection);
    RUN_TEST(test_sum_by_run_missing_run);
    RUN_TEST(test_read_fail_closed_null_args);
    return UNITY_END();
}
