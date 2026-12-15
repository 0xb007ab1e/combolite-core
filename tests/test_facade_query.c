/* ADR-0018 F1: CMBQL query submission + streaming row iteration over the PUBLIC
 * facade. An external consumer compiles a query, binds typed parameters, and
 * reads typed columns - all through the opaque ABI, never touching an internal
 * row/cursor/compile/param type.
 *
 * Data is seeded with a direct engine writer (create a table, insert rows,
 * commit, close), then the facade reopens the at-rest archive and queries it -
 * exactly the external-consumer path. The query assertions use ONLY the public
 * facade + public cdb_value surface.
 *
 * This is an untrusted-input boundary, so the suite is adversarial: malformed
 * text is rejected typed (never executes), bounds fail closed, a bound parameter
 * is treated as data (not interpolated), double-close is guarded, and a forced
 * open failure leaks nothing (ASan+UBSan). A chaos variant (CDB_FACADE_QUERY_
 * CHAOS=1) mis-maps a column so the round-trip assert goes red (red->green). */
#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "unity.h"

/* Public facade + public value surface (what a consumer sees). */
#include "combolite/cdb_db.h"
#include "combolite/cdb_env.h"
#include "combolite/cdb_value.h"

/* Internal engine headers: TEST-ONLY, to seed data the facade then queries. */
#include "cdb_db.h"
#include "cdb_doc.h"
#include "cdb_header.h"
#include "cdb_index.h"
#include "cdb_pager.h"
#include "cdb_table.h"

#ifndef CDB_TEST_TMPDIR
#define CDB_TEST_TMPDIR "."
#endif

#define WR_PAGE_LOG2 12u
#define WR_PAGE (1u << WR_PAGE_LOG2)
#define WR_NODES 16u
#define WR_FREE 4096u
#define WR_DOC_MAX 4096u

static cdb_hostenv he;
static cdb_env env;
static char dir[192];
static char base[220];

/* Writer (engine) buffers, malloc'd in setUp, freed in tearDown. */
static cdb_db wdb;
static int wdb_open;
static void *wbufs[16];
static unsigned n_wbufs;

/* The facade connection a test opened. Tracked so tearDown can close it even
 * when an adversarial/chaos assertion aborts a test mid-way (Unity longjmps),
 * so a leaked open handle never contends with the next test's seed. */
static cdb_conn *cur_conn;

static void *wb(size_t n)
{
    void *p = calloc(1, n);
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_TRUE(n_wbufs < sizeof wbufs / sizeof wbufs[0]);
    wbufs[n_wbufs++] = p;
    return p;
}

/* Seeds a `books` table (id int PK, title string, year int) with three rows,
 * then closes the writer so the archive is at rest for the facade to reopen. */
static void seed_books(void)
{
    static const struct {
        int64_t id;
        const char *title;
        int64_t year;
    } rows[] = {
        {1342, "Pride and Prejudice", 1813},
        {11, "Alice in Wonderland", 1865},
        {1661, "Sherlock Holmes", 1892},
    };
    cdb_db_config cfg;
    cdb_header h;
    cdb_table_column cols[3];
    unsigned pk = 0;
    cdb_table_def def;
    uint64_t T, entry;
    size_t i;
    uint8_t b[256];
    cdb_value_writer w;

    memset(&cfg, 0, sizeof cfg);
    cfg.pager.arena = wb((size_t)(WR_NODES * 2u + 2u) * WR_PAGE);
    cfg.pager.arena_size = (size_t)(WR_NODES * 2u + 2u) * WR_PAGE;
    cfg.pager.nodes = wb(WR_NODES * sizeof(cdb_pager_node));
    cfg.pager.node_cap = WR_NODES;
    cfg.pager.free_list = wb(WR_FREE * sizeof(cdb_free_extent));
    cfg.pager.free_cap = WR_FREE;
    cfg.record_buf = wb(WR_DOC_MAX + 2u * WR_PAGE);
    cfg.record_buf_size = WR_DOC_MAX + 2u * WR_PAGE;
    cfg.catalog_work.bytes = wb(cdb_index_work_size(WR_PAGE));
    cfg.catalog_work.bytes_size = cdb_index_work_size(WR_PAGE);
    cfg.catalog_work.entries = wb(cdb_index_entries_needed(WR_PAGE) * sizeof(cdb_index_entry));
    cfg.catalog_work.entries_cap = cdb_index_entries_needed(WR_PAGE);
    cfg.catalog_page = wb(WR_PAGE);
    cfg.doc_buffers = wb(cdb_doc_buffers_size(WR_PAGE, WR_DOC_MAX));
    cfg.doc_max = WR_DOC_MAX;
    cfg.doc_stage = wb(WR_DOC_MAX + 2u * WR_PAGE);
    cfg.doc_stage_size = WR_DOC_MAX + 2u * WR_PAGE;
    cfg.idx_stage = wb(16384u);
    cfg.idx_stage_size = 16384u;
    cfg.table_buffers = wb(cdb_table_buffers_size(WR_PAGE, WR_DOC_MAX));
    cfg.durability = CDB_DURABILITY_FULL;

    memset(&h, 0, sizeof h);
    h.order = CDB_ORDER_LITTLE;
    h.layout_flags = CDB_LAYOUT_ADDR64;
    h.default_page_log2 = (uint8_t)WR_PAGE_LOG2;
    memset(h.db_id, 0x5A, sizeof h.db_id);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&wdb, &env, base, &cfg, &h));
    wdb_open = 1;

    memset(cols, 0, sizeof cols);
    cols[0].name = "id";
    cols[0].name_len = 2;
    cols[0].type = CDB_TYPE_INT;
    cols[1].name = "title";
    cols[1].name_len = 5;
    cols[1].type = CDB_TYPE_STRING;
    cols[2].name = "year";
    cols[2].name_len = 4;
    cols[2].type = CDB_TYPE_INT;
    memset(&def, 0, sizeof def);
    def.columns = cols;
    def.ncolumns = 3;
    def.primary_key = &pk;
    def.npk = 1;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_table_create(&wdb, "books", 5, &def, &T));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&wdb, CDB_DURABILITY_FULL));
    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        uint64_t fid_id, fid_title, fid_year;
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_table_column_id(&wdb, T, "id", 2, &fid_id));
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_table_column_id(&wdb, T, "title", 5, &fid_title));
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_table_column_id(&wdb, T, "year", 4, &fid_year));
        cdb_value_writer_init(&w, b, sizeof b, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
        cdb_value_begin_object(&w);
        cdb_value_field(&w, fid_id);
        cdb_value_write_int(&w, rows[i].id);
        cdb_value_field(&w, fid_title);
        cdb_value_write_string(&w, rows[i].title, strlen(rows[i].title));
        cdb_value_field(&w, fid_year);
        cdb_value_write_int(&w, rows[i].year);
        cdb_value_end_object(&w);
        TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
        TEST_ASSERT_EQUAL_INT(CDB_OK,
                              cdb_table_insert(&wdb, T, b, cdb_value_writer_len(&w), &entry));
    }
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&wdb));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&wdb));
    wdb_open = 0;
}

void setUp(void)
{
    unsigned i;
    cdb_hostenv_init(&he, &env);
    snprintf(dir, sizeof dir, "%s/facade_q_%ld", CDB_TEST_TMPDIR, (long)getpid());
    TEST_ASSERT_EQUAL_INT(CDB_OK, env.ops->mkdir(env.ctx, dir));
    snprintf(base, sizeof base, "%s/db", dir);
    for (i = 0; i < sizeof wbufs / sizeof wbufs[0]; i++) {
        wbufs[i] = NULL;
    }
    n_wbufs = 0;
    wdb_open = 0;
    cur_conn = NULL;
    seed_books();
}

void tearDown(void)
{
    char path[256];
    unsigned i;
    /* Close a facade conn the test left open (e.g. a chaos assert aborted it)
     * before removing files, so no open handle contends with the next seed. */
    if (cur_conn != NULL) {
        (void)cdb_conn_close(cur_conn);
        cur_conn = NULL;
    }
    if (wdb_open) {
        (void)cdb_db_close(&wdb);
        wdb_open = 0;
    }
    for (i = 0; i < n_wbufs; i++) {
        free(wbufs[i]);
        wbufs[i] = NULL;
    }
    n_wbufs = 0;
    snprintf(path, sizeof path, "%s.cdbarch", base);
    (void)env.ops->remove(env.ctx, path);
    (void)env.ops->rmdir(env.ctx, dir);
}

/* Opens a facade connection on the seeded archive (no create); tracks it so
 * tearDown can reclaim it if an assertion aborts the test. */
static cdb_conn *open_conn(void)
{
    cdb_conn *c = NULL;
    cdb_conn_config cfg;
    memset(&cfg, 0, sizeof cfg);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NOT_NULL(c);
    cur_conn = c;
    return c;
}

/* Closes a facade conn and clears the teardown tracker (so it is not
 * double-closed - a facade double-close would be a use-after-free). */
static void close_conn(cdb_conn *c)
{
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_close(c));
    cur_conn = NULL;
}

/* ------------------------------------------------------------- AC: submit */

static void test_query_submit_returns_handle(void)
{
    cdb_conn *c = open_conn();
    cdb_query *q = NULL;
    cdb_query_error err;
    const char *s = "SELECT title FROM Scan(\"books\") WHERE id == 1342";
    memset(&err, 0, sizeof err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, cdb_conn_query(c, s, strlen(s), &q, &err), err.message);
    TEST_ASSERT_NOT_NULL(q);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_close(q));
    close_conn(c);
}

/* ------------------------------------------------- AC: round-trip values */

/* The round-trip asserts order-independently: find the STRING column and the
 * INT column, decode each via the PUBLIC cdb_value reader. */
static void test_query_roundtrip_values_correct(void)
{
    cdb_conn *c = open_conn();
    cdb_query *q = NULL;
    cdb_query_error err;
    const char *s = "SELECT title, year FROM Scan(\"books\") WHERE id == 1342";
    int has = 0;
    size_t ncols, i;
    int saw_title = 0, saw_year = 0;

    memset(&err, 0, sizeof err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, cdb_conn_query(c, s, strlen(s), &q, &err), err.message);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_next(q, &has));
    TEST_ASSERT_TRUE(has);
    ncols = cdb_query_column_count(q);
    TEST_ASSERT_EQUAL_size_t(2u, ncols);

    for (i = 0; i < ncols; i++) {
        cdb_value_type kind = CDB_TYPE_NULL;
        const void *data = NULL;
        size_t len = 0;
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_column(q, i, &kind, &data, &len));
        if (kind == CDB_TYPE_STRING) {
            TEST_ASSERT_EQUAL_size_t(strlen("Pride and Prejudice"), len);
            TEST_ASSERT_EQUAL_MEMORY("Pride and Prejudice", data, len);
            saw_title = 1;
        } else if (kind == CDB_TYPE_INT) {
            cdb_value cv;
            TEST_ASSERT_NOT_NULL(data);
            TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_value_read(data, len, CDB_ORDER_LITTLE, &cv));
            TEST_ASSERT_EQUAL_INT(CDB_TYPE_INT, cv.type);
            TEST_ASSERT_EQUAL_INT64(1813, cv.as.i64);
            saw_year = 1;
        }
    }
    TEST_ASSERT_TRUE(saw_title);
    TEST_ASSERT_TRUE(saw_year);

    /* Exactly one matching row, then EOF. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_next(q, &has));
    TEST_ASSERT_FALSE(has);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_close(q));
    close_conn(c);
}

/* ------------------------------------------- AC: compile error, no leak */

static void test_query_compile_error_typed_no_leak(void)
{
    cdb_conn *c = open_conn();
    cdb_query *q = (cdb_query *)0x1; /* must be nulled on failure */
    cdb_query_error err;
    cdb_status st;
    const char *s = "Scan(\"books\") | not_a_stage(oops)";

    memset(&err, 0, sizeof err);
    st = cdb_conn_query(c, s, strlen(s), &q, &err);
    TEST_ASSERT_NOT_EQUAL(CDB_OK, st);
    TEST_ASSERT_NULL(q);                      /* fail-closed: no handle escapes */
    TEST_ASSERT_NOT_EQUAL(CDB_OK, err.code);  /* typed diagnostic code */
    TEST_ASSERT_NOT_EQUAL(0, err.message[0]); /* positional text, no row data */
    close_conn(c);
}

/* ------------------------------------------------------- AC: empty result */

static void test_query_empty_result(void)
{
    cdb_conn *c = open_conn();
    cdb_query *q = NULL;
    cdb_query_error err;
    const char *s = "SELECT title FROM Scan(\"books\") WHERE id == 999999";
    int has = 1;

    memset(&err, 0, sizeof err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, cdb_conn_query(c, s, strlen(s), &q, &err), err.message);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_next(q, &has));
    TEST_ASSERT_FALSE(has);
    /* A second next after EOF stays EOF, not an error. */
    has = 1;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_next(q, &has));
    TEST_ASSERT_FALSE(has);
    TEST_ASSERT_EQUAL_size_t(0u, cdb_query_column_count(q));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_close(q));
    close_conn(c);
}

/* ------------------------------ AC: bound parameter treated as data (injection) */

/* A parameterized predicate: the user value is BOUND as a typed parameter, not
 * interpolated into the query text, so it cannot alter the query's structure.
 * Binding 1661 selects exactly that row. */
static void test_query_param_bound_not_interpolated(void)
{
    cdb_conn *c = open_conn();
    cdb_query *q = NULL;
    cdb_query_error err;
    const char *s = "SELECT title FROM Scan(\"books\") WHERE id == $0";
    cdb_value pv;
    int has = 0;
    cdb_value_type kind = CDB_TYPE_NULL;
    const void *data = NULL;
    size_t len = 0;

    memset(&err, 0, sizeof err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, cdb_conn_query(c, s, strlen(s), &q, &err), err.message);

    /* Build the bound value through the public cdb_value surface (no engine
     * helper): a typed INT scalar. */
    memset(&pv, 0, sizeof pv);
    pv.type = CDB_TYPE_INT;
    pv.tag = CDB_TAG_INT;
    pv.as.i64 = 1661;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_bind(q, 0, NULL, 0, &pv));

    /* Bind after iteration begins must fail-closed. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_next(q, &has));
    TEST_ASSERT_TRUE(has);
    TEST_ASSERT_EQUAL_INT(CDB_E_STATE, cdb_query_bind(q, 1, NULL, 0, &pv));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_column(q, 0, &kind, &data, &len));
    TEST_ASSERT_EQUAL_INT(CDB_TYPE_STRING, kind);
    TEST_ASSERT_EQUAL_size_t(strlen("Sherlock Holmes"), len);
    TEST_ASSERT_EQUAL_MEMORY("Sherlock Holmes", data, len);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_next(q, &has));
    TEST_ASSERT_FALSE(has);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_close(q));
    close_conn(c);
}

/* ------------------------------------------ AC: fail-closed null + oversize */

static void test_query_failclosed_null_and_oversize(void)
{
    cdb_conn *c = open_conn();
    cdb_query *q = NULL;
    cdb_query_error err;
    int has = 0;
    size_t i;
    char *big;
    const size_t big_len = 64u * 1024u + 1u; /* one past CDB_FACADE_MAX_QUERY_TEXT */

    memset(&err, 0, sizeof err);

    /* NULL args -> CDB_E_INVALID_ARG; no handle. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_query(NULL, "x", 1, &q, &err));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_query(c, NULL, 1, &q, &err));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_query(c, "x", 1, NULL, &err));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_query(c, "x", 0, &q, &err));
    TEST_ASSERT_NULL(q);

    /* Oversize query text -> typed error, fail-closed, no handle. */
    big = malloc(big_len);
    TEST_ASSERT_NOT_NULL(big);
    for (i = 0; i < big_len; i++) {
        big[i] = ' ';
    }
    q = (cdb_query *)0x1;
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_query(c, big, big_len, &q, &err));
    TEST_ASSERT_NULL(q);
    free(big);

    /* Accessor fail-closed on NULL / wrong state. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_query_next(NULL, &has));
    TEST_ASSERT_EQUAL_size_t(0u, cdb_query_column_count(NULL));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_query_bind(NULL, 0, NULL, 0, NULL));

    close_conn(c);
}

/* ----------------------------------------------- AC: guarded double-close */

static void test_query_double_close_guarded(void)
{
    cdb_conn *c = open_conn();
    cdb_query *q = NULL;
    cdb_query_error err;
    const char *s = "SELECT title FROM Scan(\"books\")";

    memset(&err, 0, sizeof err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, cdb_conn_query(c, s, strlen(s), &q, &err), err.message);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_close(q));
    /* Second close is a guarded no-op (no use-after-free). */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_query_close(q));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_query_close(NULL));
    /* Reading a closed query is fail-closed. */
    TEST_ASSERT_EQUAL_INT(CDB_E_STATE, cdb_query_column(q, 0, NULL, NULL, NULL));
    close_conn(c);
}

/* ----------------------------- AC: forced open failure leaks nothing (ASan) */

static void test_query_forced_open_failure_no_leak(void)
{
    cdb_conn *c = open_conn();
    cdb_query *q = NULL;
    cdb_query_error err;
    const char *s = "SELECT title FROM Scan(\"books\")";
    int has = 0;

    memset(&err, 0, sizeof err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, cdb_conn_query(c, s, strlen(s), &q, &err), err.message);

    setenv("CDB_FACADE_QUERY_OPEN_FAIL", "1", 1);
    TEST_ASSERT_EQUAL_INT(CDB_E_IO, cdb_query_next(q, &has));
    unsetenv("CDB_FACADE_QUERY_OPEN_FAIL");
    TEST_ASSERT_FALSE(has);

    /* Further next on an errored query is fail-closed. */
    TEST_ASSERT_EQUAL_INT(CDB_E_STATE, cdb_query_next(q, &has));

    /* Close + conn close must free everything (ASan verifies no leak). The
     * conn also reclaims a query left un-closed. */
    close_conn(c);
}

/* ------------------------------ AC: streaming, not materialized (conn reclaims) */

/* Open a query, advance one row, then close the CONNECTION without closing the
 * query: the conn must reclaim it (no leak), proving the facade holds the query,
 * not a buffered result set. */
static void test_query_streams_conn_reclaims(void)
{
    cdb_conn *c = open_conn();
    cdb_query *q = NULL;
    cdb_query_error err;
    const char *s = "SELECT title FROM Scan(\"books\")";
    int has = 0;

    memset(&err, 0, sizeof err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, cdb_conn_query(c, s, strlen(s), &q, &err), err.message);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_query_next(q, &has));
    TEST_ASSERT_TRUE(has);
    /* Intentionally do NOT cdb_query_close(q): conn close reclaims it. */
    close_conn(c);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_query_submit_returns_handle);
    RUN_TEST(test_query_roundtrip_values_correct);
    RUN_TEST(test_query_compile_error_typed_no_leak);
    RUN_TEST(test_query_empty_result);
    RUN_TEST(test_query_param_bound_not_interpolated);
    RUN_TEST(test_query_failclosed_null_and_oversize);
    RUN_TEST(test_query_double_close_guarded);
    RUN_TEST(test_query_forced_open_failure_no_leak);
    RUN_TEST(test_query_streams_conn_reclaims);
    return UNITY_END();
}
