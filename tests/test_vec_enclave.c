#define _POSIX_C_SOURCE 200809L
/* M27 CR5d: a vector collection created in an enclave encrypts its own storage at
 * rest -- the block pages (the vectors themselves) under the enclave key via
 * block_write, and every index it owns (entry map, block map, source refs, and the
 * neighbour graph) via cdb_index domain binding. Tests: the public create gate,
 * at-rest confidentiality (red->green on the vector bytes and on the source-ref
 * index), fail-closed search without the key, and a crash sweep of the encrypted
 * insert write sequence. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "combolite/cdb_value.h"
#include "cdb_faultenv.h"
#include "cdb_page.h"
#include "cdb_vec.h"

#define FCAP (1024u * 1024u)
#define PAGE_LOG2 10u
#define PAGE (1u << PAGE_LOG2)
#define NODES 16u
#define DIMS 16u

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
static uint8_t vec_buffers[3u * PAGE];
static cdb_db_config cfg;
static cdb_db db;

/* The 16-byte I8 vector is the caller's data verbatim: finding these bytes in the
 * archive means a block page was written unencrypted. */
static const uint8_t VEC_MARKER[DIMS] = "VEC_ENCLAVE_c0f9";
/* A distinctive source entry id lands in the `sources` index key (source_store,
 * source_entry, entry): finding its big-endian bytes means that index was unencrypted. */
#define SRC_STORE 0xABCDu
#define SRC_ENTRY 0xC0FFEE99DEADBEEFull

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
    cfg.vec_buffers = vec_buffers;
    cfg.durability = CDB_DURABILITY_FULL;
    cfg.master_key_uri = "env://CDB_TEST_MK";
    cfg.aead_alg = CDB_AEAD_AES_256_GCM;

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

/* The marker encoded as a cdb_value vector, ready for insert/search. The raw
 * VEC_MARKER bytes are the value's data, so they still land verbatim in the block
 * page (and the archive scan for VEC_MARKER still proves the block is encrypted). */
static size_t enc_vec(uint8_t *buf, size_t cap)
{
    cdb_value_writer w;
    cdb_value_writer_init(&w, buf, cap, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
    cdb_value_write_vector_raw(&w, CDB_VEC_I8, DIMS, VEC_MARKER, sizeof VEC_MARKER);
    TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
    return cdb_value_writer_len(&w);
}

/* An I8, 16-dim, L2 collection in the given enclave. */
static cdb_status make_enc_coll(uint64_t enc, uint64_t *store)
{
    cdb_vec_config vc;
    memset(&vc, 0, sizeof vc);
    vc.elem = CDB_VEC_I8;
    vc.dims = DIMS;
    vc.measure = CDB_VEC_EUCLIDEAN;
    vc.model = "m";
    vc.model_len = 1;
    vc.model_version = "v1";
    vc.model_version_len = 2;
    return cdb_vec_create_in_enclave(&db, "v", 1, &vc, enc, store);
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
static void test_vec_enclave_create_gate(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u;
    cdb_vec_config vc;
    memset(&vc, 0, sizeof vc);
    vc.elem = CDB_VEC_I8;
    vc.dims = DIMS;
    vc.measure = CDB_VEC_EUCLIDEAN;
    vc.model = "m";
    vc.model_len = 1;
    vc.model_version = "v1";
    vc.model_version_len = 2;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "vgate", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG,
                          cdb_vec_create_in_enclave(&db, "v", 1, &vc, 0u, &store));
    TEST_ASSERT_EQUAL_INT(CDB_E_SECURITY,
                          cdb_vec_create_in_enclave(&db, "v", 1, &vc, 0x424242u, &store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* Red->green: a vector inserted into an enclave collection leaves neither its bytes
 * (block page) nor its source reference (sources index) in the clear, and cannot be
 * searched without opening the enclave. Neutering block_write's stamp leaks the vector
 * bytes; neutering coll_bind_domain leaks the source id. */
static void test_vec_enclave_at_rest(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u, entry = 0u;
    uint8_t src_be[8], vq[64];
    size_t vql;
    cdb_vec_hit hits[4];
    size_t n = 0u;
    cdb_status rs;

    cdb_store_u64(src_be, SRC_ENTRY, CDB_ORDER_BIG);
    vql = enc_vec(vq, sizeof vq);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "venc", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    TEST_ASSERT_EQUAL_INT(CDB_OK, make_enc_coll(enc, &store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_FULL));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_vec_insert(&db, store, vq, vql, SRC_STORE, SRC_ENTRY, &entry));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));

    /* At rest: neither the vector bytes nor the source id are in the clear. */
    TEST_ASSERT_FALSE_MESSAGE(archive_contains("venc", VEC_MARKER, sizeof VEC_MARKER),
                              "enclave vector bytes must not be in the clear at rest");
    TEST_ASSERT_FALSE_MESSAGE(archive_contains("venc", src_be, sizeof src_be),
                              "enclave vector source reference must not be in the clear at rest");

    /* Without the enclave key, a search reads an encrypted block and fails closed. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "venc", &cfg, &h));
    rs = cdb_vec_search(&db, store, vq, vql, CDB_VEC_EUCLIDEAN, hits, 4, &n);
    TEST_ASSERT_TRUE_MESSAGE(rs == CDB_E_SECURITY || rs == CDB_E_CORRUPT,
                             "search without the enclave key must fail closed");

    /* With the enclave open, the vector is found. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, enc));
    n = 0u;
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_vec_search(&db, store, vq, vql, CDB_VEC_EUCLIDEAN, hits, 4, &n));
    TEST_ASSERT_TRUE(n >= 1u);
    TEST_ASSERT_EQUAL_UINT64(entry, hits[0].entry);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* ------------------------------------------------------------ crash sweep */

static uint64_t cs_enc, cs_store;

static void cv_setup(void)
{
    cdb_header hh = settings();
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "vcrash", &cfg, &hh));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &cs_enc));
    TEST_ASSERT_EQUAL_INT(CDB_OK, make_enc_coll(cs_enc, &cs_store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static cdb_status cv_work(void)
{
    uint64_t entry = 0u;
    uint8_t vq[64];
    size_t vql = enc_vec(vq, sizeof vq);
    cdb_status s;
    if ((s = cdb_db_open(&db, &env, "vcrash", &cfg, NULL)) != CDB_OK
        || (s = cdb_db_open_enclave(&db, cs_enc)) != CDB_OK
        || (s = cdb_tx_begin(&db, CDB_DURABILITY_FULL)) != CDB_OK)
        return s; /* db is left for the reboot */
    if ((s = cdb_vec_insert(&db, cs_store, vq, vql, SRC_STORE, SRC_ENTRY, &entry))
            != CDB_OK
        || (s = cdb_tx_commit(&db)) != CDB_OK)
        return s;
    return cdb_db_close(&db);
}

/* Recovery then opening the enclave yields the vector whole or absent -- never a
 * partial or corrupt page. */
static void cv_check(void)
{
    cdb_vec_hit hits[4];
    uint8_t vq[64];
    size_t vql = enc_vec(vq, sizeof vq);
    size_t n = 0u;
    cdb_status s;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "vcrash", &cfg, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, cs_enc));
    s = cdb_vec_search(&db, cs_store, vq, vql, CDB_VEC_EUCLIDEAN, hits, 4, &n);
    TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, s, "recovered enclave vector collection must be readable");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static void test_vec_enclave_insert_crash_sweep(void)
{
    const cdb_crash_mode modes[4] = { CDB_CRASH_DROP_UNSYNCED, CDB_CRASH_KEEP_PREFIX,
                                      CDB_CRASH_TORN, CDB_CRASH_REORDER };
    const size_t tears[3] = { 0, 30, 300 };
    uint64_t total, op, base;
    unsigned runs = 0;
    int m;

    cv_setup();
    base = fe.clock.ops;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cv_work());
    total = fe.clock.ops - base;
    {
        char msg[64];
        snprintf(msg, sizeof msg, "enclave vector insert crash points: %u", (unsigned)total);
        TEST_MESSAGE(msg);
    }
    cdb_faultenv_reboot(&fe);
    cv_check();

    for (op = 1; op <= total; op++) {
        for (m = 0; m < 4; m++) {
            size_t t, nt = modes[m] == CDB_CRASH_TORN ? 3 : 1;
            for (t = 0; t < nt; t++) {
                init_env();
                cv_setup();
                cdb_faultenv_arm(&fe, op, modes[m], modes[m] == CDB_CRASH_KEEP_PREFIX ? 1 : 0,
                                 tears[t]);
                (void)cv_work();
                cdb_faultenv_reboot(&fe);
                cv_check();
                runs++;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT((unsigned)(total * 6u), runs);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_vec_enclave_create_gate);
    RUN_TEST(test_vec_enclave_at_rest);
    RUN_TEST(test_vec_enclave_insert_crash_sweep);
    return UNITY_END();
}
