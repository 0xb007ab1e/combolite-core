#define _POSIX_C_SOURCE 200809L
/* M27 CR5b: a relational table created in an enclave encrypts its own storage at
 * rest -- its row-group, pending and secondary indexes (cdb_index node + overflow
 * pages) under the enclave key, and its row bodies via the already-wired document
 * layer. Tests: the public create gate, at-rest confidentiality (red->green on the
 * index encryption), fail-closed reads without the key, and a crash sweep of the
 * encrypted insert write sequence. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "combolite/cdb_value.h"
#include "cdb_doc.h"
#include "cdb_faultenv.h"
#include "cdb_page.h"
#include "cdb_table.h"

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
static uint8_t table_buffers[4u * PAGE];
static cdb_db_config cfg;
static cdb_db db;

static uint8_t out[PAGE];

/* The primary-key value is the only place this marker appears in plaintext in a
 * caller-visible value, so finding it in the archive means the table's pk index was
 * written unencrypted. */
static const char PK_MARKER[] = "ENCLAVE_TBL_PK_c0ffee99";

static uint64_t F_REF, F_VAL;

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
    cfg.table_buffers = table_buffers;
    cfg.durability = CDB_DURABILITY_FULL;
    cfg.master_key_uri = "env://CDB_TEST_MK";
    cfg.aead_alg = CDB_AEAD_AES_256_GCM;
    TEST_ASSERT_EQUAL_size_t(cdb_table_buffers_size(PAGE, 0), sizeof table_buffers);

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

/* A two-column table (string pk "ref", int "val") created in the given enclave. */
static cdb_status make_enc_table(uint64_t enc, uint64_t *store)
{
    cdb_table_column cols[2];
    unsigned pk = 0;
    cdb_table_def def;
    cdb_status s;
    memset(cols, 0, sizeof cols);
    cols[0].name = "ref";
    cols[0].name_len = 3;
    cols[0].type = CDB_TYPE_STRING;
    cols[0].not_null = 1;
    cols[1].name = "val";
    cols[1].name_len = 3;
    cols[1].type = CDB_TYPE_INT;
    memset(&def, 0, sizeof def);
    def.columns = cols;
    def.ncolumns = 2;
    def.primary_key = &pk;
    def.npk = 1;
    if ((s = cdb_table_create_in_enclave(&db, "t", 1, &def, enc, store)) != CDB_OK)
        return s;
    if ((s = cdb_table_column_id(&db, *store, "ref", 3, &F_REF)) != CDB_OK)
        return s;
    return cdb_table_column_id(&db, *store, "val", 3, &F_VAL);
}

/* The row {ref: PK_MARKER, val}. */
static size_t enc_row(uint8_t *buf, size_t cap, int64_t val)
{
    cdb_value_writer w;
    cdb_value_writer_init(&w, buf, cap, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
    cdb_value_begin_object(&w);
    cdb_value_field(&w, F_REF);
    cdb_value_write_string(&w, PK_MARKER, strlen(PK_MARKER));
    cdb_value_field(&w, F_VAL);
    cdb_value_write_int(&w, val);
    cdb_value_end_object(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
    return cdb_value_writer_len(&w);
}

/* The pk lookup key: an array of the index's leading columns, here [PK_MARKER]. */
static size_t enc_pk_key(uint8_t *buf, size_t cap)
{
    cdb_value_writer w;
    cdb_value_writer_init(&w, buf, cap, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
    cdb_value_begin_array(&w);
    cdb_value_write_string(&w, PK_MARKER, strlen(PK_MARKER));
    cdb_value_end_array(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
    return cdb_value_writer_len(&w);
}

/* Does the live archive image contain needle? (A plaintext leak check.) */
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
static void test_table_enclave_create_gate(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u;
    cdb_table_column col = { 0 };
    unsigned pk = 0;
    cdb_table_def def;
    col.name = "ref";
    col.name_len = 3;
    col.type = CDB_TYPE_STRING;
    col.not_null = 1;
    memset(&def, 0, sizeof def);
    def.columns = &col;
    def.ncolumns = 1;
    def.primary_key = &pk;
    def.npk = 1;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tgate", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_table_create_in_enclave(&db, "t", 1, &def, 0u, &store));
    TEST_ASSERT_EQUAL_INT(CDB_E_SECURITY,
                          cdb_table_create_in_enclave(&db, "t", 1, &def, 0x424242u, &store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* Red->green: a row inserted into an enclave table does not leave its primary key in
 * the clear in the archive (the pk index is encrypted), and the row cannot be read
 * back without opening the enclave. Neutering table_bind_domain leaves the pk index
 * plaintext, so the marker appears in the archive and the read succeeds. */
static void test_table_enclave_at_rest(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u, entry = 0u, e2 = 0u;
    uint8_t row[128], key[64];
    size_t rlen, klen, got = 0u;
    int found = 0;
    cdb_status rs;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tenc", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    TEST_ASSERT_EQUAL_INT(CDB_OK, make_enc_table(enc, &store));
    rlen = enc_row(row, sizeof row, 42);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_FULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_table_insert(&db, store, row, rlen, &entry));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));

    /* At rest, the pk index is encrypted: the marker is absent from the archive. */
    TEST_ASSERT_FALSE_MESSAGE(archive_contains("tenc", PK_MARKER, strlen(PK_MARKER)),
                              "enclave table primary key must not be in the clear at rest");

    /* Without the enclave key, a pk lookup reads an encrypted index node and fails
     * closed. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tenc", &cfg, &h));
    klen = enc_pk_key(key, sizeof key);
    rs = cdb_table_find(&db, store, key, klen, &e2, &found);
    TEST_ASSERT_TRUE_MESSAGE(rs == CDB_E_SECURITY || rs == CDB_E_CORRUPT,
                             "pk lookup without the enclave key must fail closed");

    /* With the enclave open, the row is found and reads back. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, enc));
    found = 0;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_table_find(&db, store, key, klen, &e2, &found));
    TEST_ASSERT_TRUE(found);
    TEST_ASSERT_EQUAL_UINT64(entry, e2);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_table_get(&db, store, e2, out, sizeof out, &got));
    {
        cdb_value obj, v;
        int f = 0;
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_value_read(out, got, CDB_ORDER_LITTLE, &obj));
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_value_object_get(&obj, CDB_ORDER_LITTLE, F_REF, &v, &f));
        TEST_ASSERT_TRUE(f);
    }
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* ------------------------------------------------------------ crash sweep */

static uint64_t cs_enc, cs_store;

static void ct_setup(void)
{
    cdb_header hh = settings();
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tcrash", &cfg, &hh));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &cs_enc));
    TEST_ASSERT_EQUAL_INT(CDB_OK, make_enc_table(cs_enc, &cs_store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static cdb_status ct_work(void)
{
    uint8_t row[128];
    uint64_t entry = 0u;
    size_t rlen;
    cdb_status s;
    if ((s = cdb_db_open(&db, &env, "tcrash", &cfg, NULL)) != CDB_OK
        || (s = cdb_db_open_enclave(&db, cs_enc)) != CDB_OK
        || (s = cdb_tx_begin(&db, CDB_DURABILITY_FULL)) != CDB_OK)
        return s; /* db is left for the reboot */
    rlen = enc_row(row, sizeof row, 7);
    if ((s = cdb_table_insert(&db, cs_store, row, rlen, &entry)) != CDB_OK
        || (s = cdb_tx_commit(&db)) != CDB_OK)
        return s;
    return cdb_db_close(&db);
}

/* Recovery runs with the enclave closed (the deferral path); opening it then yields
 * the row whole or absent -- never a partial or corrupt page. */
static void ct_check(void)
{
    uint8_t key[64];
    uint64_t e2 = 0u;
    size_t klen, got = 0u;
    int found = 0;
    cdb_status s;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "tcrash", &cfg, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, cs_enc));
    klen = enc_pk_key(key, sizeof key);
    s = cdb_table_find(&db, cs_store, key, klen, &e2, &found);
    TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, s, "recovered enclave table must be readable");
    if (found) {
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_table_get(&db, cs_store, e2, out, sizeof out, &got));
        TEST_ASSERT_TRUE(got > 0u);
    }
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static void test_table_enclave_insert_crash_sweep(void)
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
        snprintf(msg, sizeof msg, "enclave table insert crash points: %u", (unsigned)total);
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
    RUN_TEST(test_table_enclave_create_gate);
    RUN_TEST(test_table_enclave_at_rest);
    RUN_TEST(test_table_enclave_insert_crash_sweep);
    return UNITY_END();
}
