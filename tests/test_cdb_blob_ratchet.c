/* #18 coverage ratchet: targeted residual error/edge/branch coverage of
 * src/cdb_blob.c (streaming + content-addressed blob storage, SHA-256/HMAC
 * integrity, external-file + dedup paths). Test-only; zero production change.
 *
 * Fixture lineage: test_blob_external.c (faultenv + cdb_db harness) augmented
 * with page_buf/scratch_buf from test_blob.c for the pager-level writer/reader.
 *
 * Gate-friction discipline (AC13): every local is initialized at declaration,
 * every pointer is guarded before deref, and each NULL / negative / abuse path
 * ASSERTS the returned cdb_status (fail-closed contract, master §4 / §7) — not
 * merely "does not crash".
 *
 * Documented accepted shortfall (ideation §8, no src seam): the truncated-chain
 * guard in cdb_blob_read_chunk (`next_page == 0` while bytes remain) is
 * defensive-only — cdb_overflow_chain_page already rejects a non-last page with
 * a zero link (`last ? next != 0 : next == 0 -> CDB_E_CORRUPT`) at load time, so
 * a chain that would reach that line is caught earlier. It is left uncovered
 * rather than forcing a production testability seam. */
#include <stdint.h>
#include <string.h>

#include "unity.h"
#include "combolite/cdb_blob.h"
#include "combolite/cdb_crypto.h"
#include "cdb_db.h"
#include "cdb_faultenv.h"

#define FCAP (256u * 1024u)
#define PAGE_LOG2 9u
#define PAGE (1u << PAGE_LOG2)
#define NODES 32u
#define STORE_ID 77u
#define DOMAIN 0u

static uint8_t env_arena[CDB_FAULTENV_MAX_FILES * 3u * FCAP];
static cdb_fault_record env_records[CDB_FAULTENV_MAX_FILES * 4096u];
static cdb_faultenv fe;
static cdb_env env;

static uint8_t arena[NODES * 2u * PAGE + 2u * PAGE];
static cdb_pager_node nodes[NODES];
static cdb_free_extent free_list[4096];
static uint8_t record_buf[2048];
static uint8_t cat_work[16384];
static cdb_index_entry cat_entries[512];
static uint8_t cat_page[PAGE];
static uint8_t doc_buffers[8u * PAGE];
static uint8_t doc_stage[4096];
static uint8_t page_buf[PAGE];
static uint8_t scratch_buf[PAGE];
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

static cdb_header settings(void)
{
    cdb_header h;
    unsigned i;
    memset(&h, 0, sizeof h);
    h.order = CDB_ORDER_LITTLE;
    h.layout_flags = CDB_LAYOUT_ADDR64;
    h.default_page_log2 = (uint8_t)PAGE_LOG2;
    for (i = 0; i < 16; i++)
        h.db_id[i] = (uint8_t)(0x40 + i);
    return h;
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
    cfg.durability = CDB_DURABILITY_FULL;
}

void tearDown(void) {}

static void open_db(const char *name)
{
    cdb_header h = settings();
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, name, &cfg, &h));
}

/* Writes a small blob through the pager-level streaming writer and returns its
 * ref. db must already be open. All intermediate statuses are asserted. */
static void write_small_blob(const void *data, size_t len, cdb_blob_ref *out)
{
    cdb_blob_writer w;
    cdb_status s = CDB_OK;
    memset(&w, 0, sizeof w);
    s = cdb_blob_write_begin(&db.pager, STORE_ID, scratch_buf, NULL, &w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    s = cdb_blob_write_chunk(&w, data, len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    s = cdb_blob_write_end(&w, out);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
}

/* AC3: writer guard / edge paths each return their documented status. */
static void test_blob_writer_guards(void)
{
    cdb_blob_writer w;
    cdb_blob_writer zero;
    cdb_blob_ref ref;
    cdb_status s = CDB_OK;
    uint8_t one = 0x5Au;

    memset(&w, 0, sizeof w);
    memset(&zero, 0, sizeof zero);
    memset(&ref, 0, sizeof ref);

    /* write_begin NULL-arg guards: pager / scratch / writer. */
    s = cdb_blob_write_begin(NULL, STORE_ID, scratch_buf, NULL, &w);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    open_db("wr_guards");

    s = cdb_blob_write_begin(&db.pager, STORE_ID, NULL, NULL, &w);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_write_begin(&db.pager, STORE_ID, scratch_buf, NULL, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* write_chunk state guards: NULL writer and a not-open writer. */
    s = cdb_blob_write_chunk(NULL, &one, 1u);
    TEST_ASSERT_EQUAL_INT(CDB_E_STATE, s);
    s = cdb_blob_write_chunk(&zero, &one, 1u);
    TEST_ASSERT_EQUAL_INT(CDB_E_STATE, s);

    /* Open a real writer for the remaining chunk / end branches. */
    s = cdb_blob_write_begin(&db.pager, STORE_ID, scratch_buf, NULL, &w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    /* len == 0 is a no-op (checked before the data-NULL guard). */
    s = cdb_blob_write_chunk(&w, NULL, 0u);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    /* data == NULL with len > 0 is rejected. */
    s = cdb_blob_write_chunk(&w, NULL, 1u);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* write_end guards: NULL out_ref, NULL writer, not-open writer. */
    s = cdb_blob_write_end(&w, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_write_end(NULL, &ref);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_write_end(&zero, &ref);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* The real writer never wrote bytes; abort closes it cleanly. */
    s = cdb_blob_write_abort(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_INT(0, w.is_open);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC4: write_abort is NULL / not-open safe and idempotent (each CDB_OK). */
static void test_blob_abort_guards(void)
{
    cdb_blob_writer w;
    cdb_blob_writer zero;
    cdb_status s = CDB_OK;
    static uint8_t payload[2048];

    memset(&w, 0, sizeof w);
    memset(&zero, 0, sizeof zero);
    memset(payload, 0xC7, sizeof payload);

    /* NULL writer and a never-opened writer both no-op to CDB_OK. */
    s = cdb_blob_write_abort(NULL);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    s = cdb_blob_write_abort(&zero);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    open_db("ab_guards");

    /* A multi-page in-progress write: abort walks and frees the whole chain. */
    s = cdb_blob_write_begin(&db.pager, STORE_ID, scratch_buf, NULL, &w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    s = cdb_blob_write_chunk(&w, payload, sizeof payload);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    s = cdb_blob_write_chunk(&w, payload, sizeof payload);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_TRUE(w.page_count > 1u);

    s = cdb_blob_write_abort(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_INT(0, w.is_open);

    /* Double-abort: now not-open, still idempotent. */
    s = cdb_blob_write_abort(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC5: reader guard + corrupt paths each return the documented typed error. */
static void test_blob_reader_guards(void)
{
    cdb_blob_reader r;
    cdb_blob_reader zero;
    cdb_blob_ref ref;
    cdb_blob_ref blob;
    cdb_status s = CDB_OK;
    uint8_t dst[16];
    size_t got = 999u;
    static const char payload[] = "ratchet reader guard payload bytes";

    memset(&r, 0, sizeof r);
    memset(&zero, 0, sizeof zero);
    memset(&ref, 0, sizeof ref);
    memset(&blob, 0, sizeof blob);
    memset(dst, 0, sizeof dst);

    open_db("rd_guards");

    /* read_begin NULL-arg guards: pager / ref / page_buf / reader. */
    s = cdb_blob_read_begin(NULL, STORE_ID, &ref, page_buf, CDB_BLOB_VERIFY_DEFAULT, NULL, &r);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_read_begin(&db.pager, STORE_ID, NULL, page_buf, CDB_BLOB_VERIFY_DEFAULT, NULL, &r);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_read_begin(&db.pager, STORE_ID, &ref, NULL, CDB_BLOB_VERIFY_DEFAULT, NULL, &r);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_read_begin(&db.pager, STORE_ID, &ref, page_buf, CDB_BLOB_VERIFY_DEFAULT, NULL, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* first_page == 0 while total_len > 0 is structurally corrupt. NO_VERIFY
     * isolates the structural check from the hash check. */
    memset(&ref, 0, sizeof ref);
    ref.total_len = 8u;
    ref.first_page = 0u;
    s = cdb_blob_read_begin(&db.pager, STORE_ID, &ref, page_buf, CDB_BLOB_NO_VERIFY, NULL, &r);
    TEST_ASSERT_EQUAL_INT(CDB_E_CORRUPT, s);

    /* A real blob gives an open reader for the read_chunk guards. */
    write_small_blob(payload, sizeof payload - 1u, &blob);
    s = cdb_blob_read_begin(&db.pager, STORE_ID, &blob, page_buf, CDB_BLOB_NO_VERIFY, NULL, &r);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    /* cap > 0 with dest == NULL is rejected. */
    s = cdb_blob_read_chunk(&r, NULL, sizeof dst, &got);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    /* out_len == NULL is rejected. */
    s = cdb_blob_read_chunk(&r, dst, sizeof dst, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    /* cap == 0 is a well-defined no-op returning zero bytes. */
    got = 999u;
    s = cdb_blob_read_chunk(&r, NULL, 0u, &got);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_size_t(0u, got);

    s = cdb_blob_read_end(&r);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    /* read_chunk NULL reader and not-open reader. */
    s = cdb_blob_read_chunk(NULL, dst, sizeof dst, &got);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_read_chunk(&zero, dst, sizeof dst, &got);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* read_end NULL and not-open are no-ops. */
    s = cdb_blob_read_end(NULL);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    s = cdb_blob_read_end(&zero);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    s = cdb_blob_free(&db.pager, STORE_ID, &blob, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC6: both empty-blob verify arms, plus a NO_VERIFY opt-out roundtrip. */
static void test_blob_read_verify_paths(void)
{
    cdb_blob_reader r;
    cdb_blob_writer w;
    cdb_blob_ref ref;
    cdb_blob_ref data_ref;
    cdb_status s = CDB_OK;
    uint8_t got[64];
    size_t out_len = 999u;
    static const char payload[] = "verify-path roundtrip content for the ratchet suite";

    memset(&r, 0, sizeof r);
    memset(&w, 0, sizeof w);
    memset(&ref, 0, sizeof ref);
    memset(&data_ref, 0, sizeof data_ref);
    memset(got, 0, sizeof got);

    open_db("rd_verify");

    /* An empty blob carries the SHA-256 of the empty input; verify-on-open
     * matches and the reader opens cleanly. */
    s = cdb_blob_write_begin(&db.pager, STORE_ID, scratch_buf, NULL, &w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    s = cdb_blob_write_end(&w, &ref);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_UINT64(0u, ref.total_len);

    s = cdb_blob_read_begin(&db.pager, STORE_ID, &ref, page_buf, CDB_BLOB_VERIFY_DEFAULT, NULL, &r);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    out_len = 999u;
    s = cdb_blob_read_chunk(&r, got, sizeof got, &out_len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_size_t(0u, out_len);
    s = cdb_blob_read_end(&r);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    /* Same empty ref with a corrupted hash fails closed on open (verify arm). */
    {
        cdb_blob_ref bad = ref;
        bad.hash[0] ^= 0xFFu;
        s = cdb_blob_read_begin(&db.pager, STORE_ID, &bad, page_buf, CDB_BLOB_VERIFY_DEFAULT, NULL,
                                &r);
        TEST_ASSERT_EQUAL_INT(CDB_E_CORRUPT, s);
    }

    /* NO_VERIFY opt-out roundtrip returns the exact bytes (hash branches off). */
    write_small_blob(payload, sizeof payload - 1u, &data_ref);
    s = cdb_blob_read_begin(&db.pager, STORE_ID, &data_ref, page_buf, CDB_BLOB_NO_VERIFY, NULL, &r);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    out_len = 0u;
    s = cdb_blob_read_chunk(&r, got, sizeof got, &out_len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_size_t(sizeof payload - 1u, out_len);
    TEST_ASSERT_EQUAL_MEMORY(payload, got, sizeof payload - 1u);
    s = cdb_blob_read_end(&r);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    s = cdb_blob_free(&db.pager, STORE_ID, &data_ref, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC7: the size_t-conversion overflow guard, both arms and the boundary. */
static void test_blob_len_within_guard(void)
{
    cdb_status below = CDB_OK;
    cdb_status equal = CDB_OK;
    cdb_status above = CDB_OK;

    below = cdb_blob_len_within_for_test(5u, 10u);
    TEST_ASSERT_EQUAL_INT(CDB_OK, below);
    /* Equality boundary: total_len == size_max still fits. */
    equal = cdb_blob_len_within_for_test(10u, 10u);
    TEST_ASSERT_EQUAL_INT(CDB_OK, equal);
    /* total_len > size_max overflows and is rejected. */
    above = cdb_blob_len_within_for_test(11u, 10u);
    TEST_ASSERT_EQUAL_INT(CDB_E_OVERFLOW, above);
}

/* AC8: external-path construction + external store/read guards. */
static void test_blob_external_guards(void)
{
    cdb_blob_ref ref;
    cdb_blob_ref stored;
    cdb_status s = CDB_OK;
    char path[CDB_DB_PATH_MAX];
    char tiny[4];
    uint8_t small[8];
    uint8_t one = 0x11u;
    size_t out_len = 999u;
    const cdb_env_ops *saved_ops = NULL;
    static const char payload[] = "external attachment body for the ratchet guard suite";

    memset(&ref, 0, sizeof ref);
    memset(&stored, 0, sizeof stored);
    memset(path, 0, sizeof path);
    memset(tiny, 0, sizeof tiny);
    memset(small, 0, sizeof small);

    open_db("ext_guards");

    /* path_for_test NULL-arg guards: db / ref / out. */
    s = cdb_blob_external_path_for_test(NULL, &ref, path, sizeof path);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_external_path_for_test(&db, NULL, path, sizeof path);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_external_path_for_test(&db, &ref, NULL, sizeof path);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* Undersized cap: the content-addressed path cannot fit, rejected. */
    s = cdb_blob_external_path_for_test(&db, &ref, tiny, sizeof tiny);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* store NULL-arg guards: db / out_ref / (len > 0 && data == NULL). */
    s = cdb_blob_store_external_db(NULL, STORE_ID, &one, 1u, NULL, &ref);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_store_external_db(&db, STORE_ID, &one, 1u, NULL, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_store_external_db(&db, STORE_ID, NULL, 1u, NULL, &ref);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* read NULL-arg / flag guards: out_len NULL, dest NULL with cap>0,
     * not-external-flag. */
    s = cdb_blob_read_external_db(NULL, &ref, CDB_BLOB_VERIFY_DEFAULT, NULL, small, sizeof small,
                                  &out_len);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_read_external_db(&db, &ref, CDB_BLOB_VERIFY_DEFAULT, NULL, small, sizeof small,
                                  NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_read_external_db(&db, &ref, CDB_BLOB_VERIFY_DEFAULT, NULL, NULL, sizeof small,
                                  &out_len);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    /* ref has flags == 0: not an external-file blob. */
    s = cdb_blob_read_external_db(&db, &ref, CDB_BLOB_VERIFY_DEFAULT, NULL, small, sizeof small,
                                  &out_len);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* Real external store, then a destination smaller than the body is rejected
     * before any bytes are returned. */
    s = cdb_blob_store_external_db(&db, STORE_ID, payload, sizeof payload - 1u, NULL, &stored);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_UINT32(0x01u, stored.flags & 0x01u);
    out_len = 999u;
    s = cdb_blob_read_external_db(&db, &stored, CDB_BLOB_VERIFY_DEFAULT, NULL, small, sizeof small,
                                  &out_len);
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, s);
    TEST_ASSERT_EQUAL_size_t(0u, out_len);

    /* With the environment's file ops removed, external store and read report
     * the feature unsupported (fail closed, not a crash). */
    saved_ops = db.env.ops;
    db.env.ops = NULL;
    s = cdb_blob_store_external_db(&db, STORE_ID, &one, 1u, NULL, &ref);
    TEST_ASSERT_EQUAL_INT(CDB_E_UNSUPPORTED, s);
    out_len = 999u;
    s = cdb_blob_read_external_db(&db, &stored, CDB_BLOB_VERIFY_DEFAULT, NULL, page_buf, sizeof page_buf,
                                  &out_len);
    TEST_ASSERT_EQUAL_INT(CDB_E_UNSUPPORTED, s);
    db.env.ops = saved_ops;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* AC9: free + dedup guard paths each return the documented status. */
static void test_blob_free_dedup_guards(void)
{
    cdb_blob_ref ref;
    cdb_blob_writer w;
    cdb_blob_ref out;
    cdb_status s = CDB_OK;
    uint8_t *saved_cat = NULL;

    memset(&ref, 0, sizeof ref);
    memset(&w, 0, sizeof w);
    memset(&out, 0, sizeof out);

    /* cdb_blob_free NULL-arg guard (pager). */
    s = cdb_blob_free(NULL, STORE_ID, &ref, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    open_db("free_guards");

    s = cdb_blob_free(&db.pager, STORE_ID, NULL, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_free(&db.pager, STORE_ID, &ref, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* Trivial free: first_page == 0 is a no-op. */
    s = cdb_blob_free(&db.pager, STORE_ID, &ref, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    /* Trivial free: total_len == 0 (with a non-zero first_page) is a no-op. */
    ref.first_page = 3u;
    ref.total_len = 0u;
    s = cdb_blob_free(&db.pager, STORE_ID, &ref, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    /* cdb_blob_free_db NULL-arg guards: db / ref / page_buf. */
    memset(&ref, 0, sizeof ref);
    s = cdb_blob_free_db(NULL, STORE_ID, DOMAIN, &ref, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_free_db(&db, STORE_ID, DOMAIN, NULL, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_free_db(&db, STORE_ID, DOMAIN, &ref, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* Trivial free_db: first_page == 0 and total_len == 0 are no-ops. */
    s = cdb_blob_free_db(&db, STORE_ID, DOMAIN, &ref, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    ref.first_page = 3u;
    ref.total_len = 0u;
    s = cdb_blob_free_db(&db, STORE_ID, DOMAIN, &ref, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    /* cdb_blob_write_end_db NULL-arg guards: db / writer / out_ref. */
    s = cdb_blob_write_end_db(NULL, &w, DOMAIN, &out);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_write_end_db(&db, NULL, DOMAIN, &out);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_blob_write_end_db(&db, &w, DOMAIN, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* blob_dedup_open requires catalog work memory: without it, the dedup path
     * fails closed with CDB_E_STATE (reached before any chain is touched, so a
     * fabricated locator is safe). */
    memset(&ref, 0, sizeof ref);
    ref.first_page = 5u;
    ref.total_len = 10u;
    saved_cat = db.cfg.catalog_work.bytes;
    db.cfg.catalog_work.bytes = NULL;
    s = cdb_blob_free_db(&db, STORE_ID, DOMAIN, &ref, page_buf);
    TEST_ASSERT_EQUAL_INT(CDB_E_STATE, s);
    db.cfg.catalog_work.bytes = saved_cat;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_blob_writer_guards);
    RUN_TEST(test_blob_abort_guards);
    RUN_TEST(test_blob_reader_guards);
    RUN_TEST(test_blob_read_verify_paths);
    RUN_TEST(test_blob_len_within_guard);
    RUN_TEST(test_blob_external_guards);
    RUN_TEST(test_blob_free_dedup_guards);
    return UNITY_END();
}
