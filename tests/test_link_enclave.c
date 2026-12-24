#define _POSIX_C_SOURCE 200809L
/* M27 CR5c: a link endpoint that resolves to an enclave (domained) store must be an
 * opaque reference. A raw entry/point ref into an enclave is refused (fail closed),
 * so the public $links index never records a real enclave store/entry -- the
 * relationship stays pseudonymized at rest. Entity content is already encrypted in
 * its own store (CR5a/b). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "combolite/cdb_value.h"
#include "cdb_doc.h"
#include "cdb_faultenv.h"
#include "cdb_link.h"

#define FCAP (768u * 1024u)
#define PAGE_LOG2 10u
#define PAGE (1u << PAGE_LOG2)
#define NODES 16u

static uint8_t env_arena[CDB_FAULTENV_MAX_FILES * 3u * FCAP];
static cdb_fault_record env_records[CDB_FAULTENV_MAX_FILES * 4096u];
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
static cdb_db_config cfg;
static cdb_db db;

static void init_env(void)
{
    cdb_faultenv_config c;
    c.arena = env_arena;
    c.file_capacity = FCAP;
    c.records = env_records;
    c.records_per_file = 4096;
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

static size_t a_doc(uint8_t *buf, size_t cap)
{
    cdb_value_writer w;
    cdb_value_writer_init(&w, buf, cap, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
    cdb_value_begin_object(&w);
    cdb_value_field(&w, 1);
    cdb_value_write_int(&w, 1);
    cdb_value_end_object(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
    return cdb_value_writer_len(&w);
}

static cdb_ref ent(uint64_t store, uint64_t entry)
{
    cdb_ref r;
    memset(&r, 0, sizeof r);
    r.store = store;
    r.entry = entry;
    r.flags = CDB_REF_ENTRY;
    return r;
}

/* A link whose enclave endpoint is a raw (store, entry) ref must be refused; the same
 * endpoint as an opaque ref is allowed; a public-to-public link is unaffected.
 * Red->green: neutering ref_enclave_guard lets the raw enclave link through. */
static void test_link_enclave_requires_opaque_ref(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, pub = 0u, sec = 0u, type = 0u;
    uint64_t pe = 0u, pe2 = 0u, se = 0u;
    uint8_t body[64];
    size_t blen;

    blen = a_doc(body, sizeof body);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "lenc", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_store(&db, "pub", 3, CDB_MODEL_DOCUMENT, &pub));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_db_create_store_in_enclave(&db, "sec", 3, CDB_MODEL_DOCUMENT, enc, &sec));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_link_define_type(&db, "rel", 3, CDB_CARD_N_M, 0, 0, &type));

    /* Two public entries and one enclave entry. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_FULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_insert(&db, pub, NULL, 0, body, blen, &pe));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_insert(&db, pub, NULL, 0, body, blen, &pe2));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_insert(&db, sec, NULL, 0, body, blen, &se));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_FULL));
    /* Public to public: unaffected. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_link_add(&db, type, ent(pub, pe), ent(pub, pe2), 1.0f, 0));
    /* A raw enclave ref on either end is refused -- it would record the real enclave
     * store/entry in the public index. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        CDB_E_SECURITY, cdb_link_add(&db, type, ent(sec, se), ent(pub, pe), 1.0f, 0),
        "a raw enclave ref as the link source must be refused");
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        CDB_E_SECURITY, cdb_link_add(&db, type, ent(pub, pe), ent(sec, se), 1.0f, 0),
        "a raw enclave ref as the link target must be refused");
    /* The same enclave endpoint as an opaque ref is allowed (the token does not leak
     * the real id). */
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_link_add(&db, type, cdb_ref_opaque(enc, 0xABCDu), ent(pub, pe), 1.0f, 0));
    /* Remove is guarded too: a raw enclave ref is refused. */
    TEST_ASSERT_EQUAL_INT(CDB_E_SECURITY, cdb_link_remove(&db, type, ent(sec, se), ent(pub, pe)));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_link_enclave_requires_opaque_ref);
    return UNITY_END();
}
