#define _POSIX_C_SOURCE 200809L
/* M27 CR5e: a time-series store created in an enclave encrypts its own storage at
 * rest -- the block pages (the data points) under the enclave key via blk_write, and
 * every index it owns (series keys, series records, the block index, the held-point
 * buffer) via cdb_index domain binding. Tests: the public create gate, at-rest
 * confidentiality (red->green on the point bytes and on the series-key index),
 * fail-closed range reads without the key, and a crash sweep of the encrypted append
 * write sequence. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "combolite/cdb_value.h"
#include "cdb_faultenv.h"
#include "cdb_page.h"
#include "cdb_ts.h"

#define FCAP (1024u * 1024u)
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
static uint8_t doc_stage[4096];
static uint8_t idx_stage[16u * 1024u];
static uint8_t ts_buffers[3u * PAGE];
static uint8_t ts_work[(CDB_TS_BLOCK_MAX_POINTS + 1u) * sizeof(cdb_ts_point)];
static cdb_db_config cfg;
static cdb_db db;

/* The series name is the series key in the `keys` index: finding it in the archive
 * means that index was written unencrypted. */
static const char KEY_MARKER[] = "TS_ENCLAVE_KEY_c0ffee99";
/* A string field value in the point lands in the block page: finding it means the
 * block was written unencrypted. */
static const char PT_MARKER[] = "TS_ENCLAVE_POINT_dead99";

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
    cfg.doc_stage = doc_stage;
    cfg.doc_stage_size = sizeof doc_stage;
    cfg.idx_stage = idx_stage;
    cfg.idx_stage_size = sizeof idx_stage;
    cfg.ts_buffers = ts_buffers;
    cfg.ts_work = ts_work;
    cfg.ts_work_size = sizeof ts_work;
    cfg.durability = CDB_DURABILITY_FULL;
    cfg.master_key_uri = "env://CDB_TEST_MK";
    cfg.aead_alg = CDB_AEAD_AES_256_GCM;
    TEST_ASSERT_EQUAL_size_t(cdb_ts_work_size(), sizeof ts_work);

    setenv("CDB_TEST_MK",
           "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", 1);
    setenv("CDB_TEST_ENC",
           "11223344556677889900aabbccddeeff11223344556677889900aabbccddeeff", 1);
}

void tearDown(void) {}

static cdb_header settings(void)
{
    cdb_header h;
    memset(&h, 0, sizeof h);
    h.order = CDB_ORDER_LITTLE;
    h.layout_flags = CDB_LAYOUT_ADDR64;
    h.default_page_log2 = (uint8_t)PAGE_LOG2;
    memset(h.db_id, 0x7A, sizeof h.db_id);
    return h;
}

/* One string field (id 1), millisecond precision. */
static cdb_ts_def one_string_field(void)
{
    cdb_ts_def d;
    memset(&d, 0, sizeof d);
    d.precision = CDB_TS_MILLIS;
    d.window = 0;
    d.nfields = 1;
    d.fields[0].id = 1;
    d.fields[0].type = CDB_TYPE_STRING;
    return d;
}

/* A point {field1: PT_MARKER} at timestamp ts. */
static size_t a_point(uint8_t *buf, size_t cap)
{
    cdb_value_writer w;
    cdb_value_writer_init(&w, buf, cap, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
    cdb_value_begin_object(&w);
    cdb_value_field(&w, 1);
    cdb_value_write_string(&w, PT_MARKER, strlen(PT_MARKER));
    cdb_value_end_object(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
    return cdb_value_writer_len(&w);
}

/* Creates the series KEY_MARKER and appends one point. */
static cdb_status seed_series(uint64_t store, uint64_t *series)
{
    cdb_ts_def d = one_string_field();
    cdb_ts_in in;
    uint8_t pbuf[128];
    int created = 0;
    cdb_status s;
    if ((s = cdb_ts_series(&db, store, KEY_MARKER, strlen(KEY_MARKER), NULL, 0, &d, series,
                           &created))
        != CDB_OK)
        return s;
    in.ts = 1000;
    in.use_clock = 0;
    in.values = pbuf;
    in.len = a_point(pbuf, sizeof pbuf);
    return cdb_ts_append(&db, store, *series, &in, 1);
}

/* The on-disk archive image, scanned for a plaintext leak. */
static int archive_contains(const char *db_name, const void *needle, size_t nlen)
{
    char path[64];
    cdb_faultdev *arch;
    const uint8_t *p;
    size_t n, i;
    snprintf(path, sizeof path, "%s.cdbarch", db_name);
    arch = cdb_faultenv_device(&fe, path);
    TEST_ASSERT_NOT_NULL(arch);
    p = arch->cfg.current;
    n = (size_t)arch->current_size;
    if (n < nlen)
        return 0;
    for (i = 0; i + nlen <= n; i++)
        if (memcmp(p + i, needle, nlen) == 0)
            return 1;
    return 0;
}

/* The create gate: enclave_id 0 is invalid, an unopened enclave is refused. */
static void test_ts_enclave_create_gate(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tsgate", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    TEST_ASSERT_EQUAL_INT(
        CDB_E_INVALID_ARG,
        cdb_ts_create_in_enclave(&db, "s", 1, CDB_TS_LATE_ACCEPT, 0, 0u, &store));
    TEST_ASSERT_EQUAL_INT(
        CDB_E_SECURITY,
        cdb_ts_create_in_enclave(&db, "s", 1, CDB_TS_LATE_ACCEPT, 0, 0x424242u, &store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* Red->green: a point appended to an enclave series leaves neither the series key nor
 * the point bytes in the clear, and cannot be range-read without opening the enclave.
 * Neutering blk_write's stamp leaks the point bytes; neutering ts_bind_domain leaks
 * the series key. */
static void test_ts_enclave_at_rest(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u, series = 0u;
    uint8_t buf[512];
    cdb_ts_row rows[8];
    size_t n = 0u;
    int64_t next = 0;
    cdb_status rs;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tsenc", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_ts_create_in_enclave(&db, "s", 1, CDB_TS_LATE_ACCEPT, 0, enc, &store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_FULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, seed_series(store, &series));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));

    /* At rest: neither the series key nor the point bytes are in the clear. */
    TEST_ASSERT_FALSE_MESSAGE(archive_contains("tsenc", KEY_MARKER, strlen(KEY_MARKER)),
                              "enclave series key must not be in the clear at rest");
    TEST_ASSERT_FALSE_MESSAGE(archive_contains("tsenc", PT_MARKER, strlen(PT_MARKER)),
                              "enclave time-series point must not be in the clear at rest");

    /* Without the enclave key, a range read touches an encrypted block and fails closed. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tsenc", &cfg, &h));
    rs = cdb_ts_range(&db, store, series, 0, 100000, buf, sizeof buf, rows, 8, &n, &next);
    TEST_ASSERT_TRUE_MESSAGE(rs == CDB_E_SECURITY || rs == CDB_E_CORRUPT,
                             "range read without the enclave key must fail closed");

    /* With the enclave open, the point is returned. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, enc));
    n = 0u;
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_ts_range(&db, store, series, 0, 100000, buf, sizeof buf, rows, 8, &n, &next));
    TEST_ASSERT_TRUE(n >= 1u);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* ------------------------------------------------------------ crash sweep */

static uint64_t cs_enc, cs_store;

static void ct_setup(void)
{
    cdb_header hh = settings();
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tscrash", &cfg, &hh));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &cs_enc));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_ts_create_in_enclave(&db, "s", 1, CDB_TS_LATE_ACCEPT, 0, cs_enc, &cs_store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static cdb_status ct_work(void)
{
    uint64_t series = 0u;
    cdb_status s;
    if ((s = cdb_db_open(&db, &env, "tscrash", &cfg, NULL)) != CDB_OK
        || (s = cdb_db_open_enclave(&db, cs_enc)) != CDB_OK
        || (s = cdb_tx_begin(&db, CDB_DURABILITY_FULL)) != CDB_OK)
        return s; /* db is left for the reboot */
    if ((s = seed_series(cs_store, &series)) != CDB_OK || (s = cdb_tx_commit(&db)) != CDB_OK)
        return s;
    return cdb_db_close(&db);
}

/* Recovery then opening the enclave yields the point whole or absent -- never a
 * partial or corrupt page. */
static void ct_check(void)
{
    uint8_t buf[512];
    cdb_ts_row rows[8];
    size_t n = 0u;
    int64_t next = 0;
    uint64_t series = 0u;
    int created = 0;
    cdb_status s;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tscrash", &cfg, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, cs_enc));
    /* A pure lookup (def NULL): the series is present (whole) or NOT_FOUND (absent) --
     * never a partial or corrupt read. */
    s = cdb_ts_series(&db, cs_store, KEY_MARKER, strlen(KEY_MARKER), NULL, 0, NULL, &series,
                      &created);
    TEST_ASSERT_TRUE_MESSAGE(s == CDB_OK || s == CDB_E_NOT_FOUND,
                             "recovered enclave series must be whole or absent");
    if (s == CDB_OK) {
        s = cdb_ts_range(&db, cs_store, series, 0, 100000, buf, sizeof buf, rows, 8, &n, &next);
        TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, s, "a recovered enclave series must be readable");
    }
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static void test_ts_enclave_append_crash_sweep(void)
{
    const cdb_crash_mode modes[4] = { CDB_CRASH_DROP_UNSYNCED, CDB_CRASH_KEEP_PREFIX,
                                      CDB_CRASH_TORN, CDB_CRASH_REORDER };
    const size_t tears[3] = { 0, 30, 300 };
    uint64_t total, op, base;
    unsigned runs = 0;
    int m;

    ct_setup();
    base = fe.clock.ops;
    TEST_ASSERT_EQUAL_INT(CDB_OK, ct_work());
    total = fe.clock.ops - base;
    {
        char msg[64];
        snprintf(msg, sizeof msg, "enclave ts append crash points: %u", (unsigned)total);
        TEST_MESSAGE(msg);
    }
    cdb_faultenv_reboot(&fe);
    ct_check();

    for (op = 1; op <= total; op++) {
        for (m = 0; m < 4; m++) {
            size_t t, nt = modes[m] == CDB_CRASH_TORN ? 3 : 1;
            for (t = 0; t < nt; t++) {
                init_env();
                ct_setup();
                cdb_faultenv_arm(&fe, op, modes[m], modes[m] == CDB_CRASH_KEEP_PREFIX ? 1 : 0,
                                 tears[t]);
                (void)ct_work();
                cdb_faultenv_reboot(&fe);
                ct_check();
                runs++;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT((unsigned)(total * 6u), runs);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_ts_enclave_create_gate);
    RUN_TEST(test_ts_enclave_at_rest);
    RUN_TEST(test_ts_enclave_append_crash_sweep);
    return UNITY_END();
}
