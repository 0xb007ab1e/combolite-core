/* M27 CR5a: a document pool created inside an enclave encrypts its pages at rest
 * and recovers all-or-nothing across a crash. ADR-0025.
 *
 * Properties under test:
 *  - Encryption (test_enclave_document_encrypted_at_rest): every page a document
 *    pool writes -- revision (data) pages and index nodes -- is encrypted under
 *    the enclave's domain key (spec 1.4/4.4). Observable, key-absence form: after
 *    a reopen that does NOT open the enclave the document cannot be read (fails
 *    closed); once the enclave is open it decrypts and matches. Without the CR5
 *    domain stamping the pages would be plaintext and the read would succeed with
 *    no key -- a red->green proof of the encryption.
 *  - Crash recovery (test_enclave_document_crash_sweep): a document insert crashed
 *    at every mutating op in every fault mode, recovered with the enclave closed
 *    then opened, is whole or absent, never partial. Red before the fix that keeps
 *    enclave revisions off the shared plaintext nibblet store (ADR-0025).
 *  - Public control (test_public_document_crash_sweep): the same insert sweep
 *    against a plaintext store, isolating the defect to the enclave path. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "combolite/cdb_value.h"
#include "cdb_catalog.h"
#include "cdb_db.h"
#include "cdb_doc.h"
#include "cdb_faultdev.h"
#include "cdb_faultenv.h"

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
static cdb_db_config cfg;
static cdb_db db;

static uint8_t out[PAGE];
static char summary_out[PAGE];
static uint8_t blob_scratch[PAGE]; /* ADR-0028: blob write scratch (one page) */
static uint8_t blob_pagebuf[PAGE]; /* ADR-0028: blob read page buffer (one page) */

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
    memset(h.db_id, 0x5D, sizeof h.db_id);
    return h;
}

/* Scope guard (fail-closed): only the document model may join an enclave this
 * slice, and the enclave must be open. */
static void test_enclave_store_scope_guard(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, sid = 0u;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "encguard", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));

    /* A non-document model is refused rather than created partly in the clear. */
    TEST_ASSERT_EQUAL_INT(
        CDB_E_UNSUPPORTED,
        cdb_db_create_store_in_enclave(&db, "tbl", 3, CDB_MODEL_RELATIONAL, enc, &sid));

    /* An enclave that is not open (here, an unknown id) is refused: its key is
     * needed to encrypt the store's pages. */
    TEST_ASSERT_EQUAL_INT(
        CDB_E_SECURITY,
        cdb_db_create_store_in_enclave(&db, "doc", 3, CDB_MODEL_DOCUMENT, 0x424242u, &sid));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* Red->green: a document in an enclave pool is encrypted at rest. */
static void test_enclave_document_encrypted_at_rest(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u, entry = 0u;
    const char *summary = "secret-summary";
    const char *marker = "ENCLAVE_DOC_sensitive_0xDEADBEEF";
    uint8_t body[256];
    size_t body_len, blen = 0u, slen = 0u;
    cdb_value_writer w;
    cdb_status rs;

    /* The body must be a canonical cdb_value object (spec 14.9.3). */
    cdb_value_writer_init(&w, body, sizeof body, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
    cdb_value_begin_object(&w);
    cdb_value_field(&w, 1);
    cdb_value_write_string(&w, marker, strlen(marker));
    cdb_value_end_object(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
    body_len = cdb_value_writer_len(&w);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "encdoc", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK,
        cdb_db_create_store_in_enclave(&db, "secrets", 7, CDB_MODEL_DOCUMENT, enc, &store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_doc_insert(&db, store, summary, strlen(summary), body, body_len, &entry));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));

    /* Reopen WITHOUT opening the enclave: the pool's data and index pages are
     * encrypted, so the read fails closed (no key in the slot). */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "encdoc", &cfg, &h));
    rs = cdb_doc_get(&db, store, entry, 0u, out, sizeof out, &blen, summary_out,
                     sizeof summary_out, &slen, NULL);
    TEST_ASSERT_TRUE_MESSAGE(rs == CDB_E_SECURITY || rs == CDB_E_CORRUPT,
                             "enclave document read without the key must fail closed");

    /* Open the enclave: the document decrypts and matches byte-for-byte. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, enc));
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_doc_get(&db, store, entry, 0u, out, sizeof out, &blen, summary_out,
                                      sizeof summary_out, &slen, NULL));
    TEST_ASSERT_EQUAL_UINT64((uint64_t)body_len, (uint64_t)blen);
    TEST_ASSERT_EQUAL_MEMORY(body, out, blen);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* ------------------------------------------------------------ crash sweep */

/* CR5a crash sweep: inserting a document into an enclave pool is a new
 * encrypted write sequence (revision/nibblet/index pages under the enclave
 * domain, journalled in one transaction). A crash at any point of the insert,
 * recovered WITHOUT the enclave open, must be all-or-nothing: the enclave's
 * transaction is deferred (spec 5.9.5, it cannot be decrypted), and once the
 * enclave is opened the document is either fully present and byte-correct or
 * absent -- never a partial or corrupt page. The REORDER mode is the one that
 * would expose a missing durability barrier in the stamped write path. */
static uint64_t cs_enc, cs_store;
static uint8_t cs_body[256];
static size_t cs_body_len;

static void cs_build_body(void)
{
    cdb_value_writer w;
    const char *marker = "CRASH_SWEEP_enclave_doc_0xC0FFEE";
    cdb_value_writer_init(&w, cs_body, sizeof cs_body, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
    cdb_value_begin_object(&w);
    cdb_value_field(&w, 1);
    cdb_value_write_string(&w, marker, strlen(marker));
    cdb_value_end_object(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
    cs_body_len = cdb_value_writer_len(&w);
}

/* Baseline: a file whose enclave and (empty) enclave document store already
 * exist and are durable. The insert is what the sweep crashes. */
static void enc_doc_setup(void)
{
    cdb_header hh = settings();
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "encdoccrash", &cfg, &hh));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &cs_enc));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_db_create_store_in_enclave(&db, "secrets", 7, CDB_MODEL_DOCUMENT, cs_enc,
                                               &cs_store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static cdb_status enc_doc_work(void)
{
    uint64_t entry = 0u;
    cdb_status s;
    if ((s = cdb_db_open(&db, &env, "encdoccrash", &cfg, NULL)) != CDB_OK
        || (s = cdb_db_open_enclave(&db, cs_enc)) != CDB_OK
        || (s = cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT)) != CDB_OK)
        return s; /* db is left for the reboot */
    if ((s = cdb_doc_insert(&db, cs_store, "sum", 3, cs_body, cs_body_len, &entry)) != CDB_OK
        || (s = cdb_tx_commit(&db)) != CDB_OK)
        return s;
    return cdb_db_close(&db);
}

/* Recovery must run with the enclave CLOSED (the deferral path), then opening
 * the enclave either produces the whole document or none of it. */
static void enc_doc_check(void)
{
    uint8_t body[256];
    char sum[64];
    size_t blen = 0u, slen = 0u;
    cdb_status s;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "encdoccrash", &cfg, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, cs_enc));
    s = cdb_doc_get(&db, cs_store, 1u, 0u, body, sizeof body, &blen, sum, sizeof sum, &slen, NULL);
    TEST_ASSERT_TRUE_MESSAGE(s == CDB_OK || s == CDB_E_NOT_FOUND,
                             "recovered enclave document must be whole or absent");
    if (s == CDB_OK) {
        TEST_ASSERT_EQUAL_UINT64((uint64_t)cs_body_len, (uint64_t)blen);
        TEST_ASSERT_EQUAL_MEMORY(cs_body, body, blen);
    }
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static void test_enclave_document_crash_sweep(void)
{
    const cdb_crash_mode modes[4] = { CDB_CRASH_DROP_UNSYNCED, CDB_CRASH_KEEP_PREFIX,
                                      CDB_CRASH_TORN, CDB_CRASH_REORDER };
    const size_t tears[3] = { 0, 30, 300 };
    uint64_t total, op, base;
    unsigned runs = 0;
    int m;

    cs_build_body();
    enc_doc_setup();
    base = fe.clock.ops;
    TEST_ASSERT_EQUAL_INT(CDB_OK, enc_doc_work());
    total = fe.clock.ops - base;
    {
        char msg[64];
        snprintf(msg, sizeof msg, "enclave doc insert crash points: %u", (unsigned)total);
        TEST_MESSAGE(msg);
    }
    cdb_faultenv_reboot(&fe);
    enc_doc_check();

    for (op = 1; op <= total; op++) {
        for (m = 0; m < 4; m++) {
            size_t t, nt = modes[m] == CDB_CRASH_TORN ? 3 : 1;
            for (t = 0; t < nt; t++) {
                init_env();
                enc_doc_setup();
                cdb_faultenv_arm(&fe, op, modes[m], modes[m] == CDB_CRASH_KEEP_PREFIX ? 1 : 0,
                                 tears[t]);
                (void)enc_doc_work();
                cdb_faultenv_reboot(&fe);
                enc_doc_check();
                runs++;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT((unsigned)(total * 6u), runs);
}

/* Classification probe: the SAME insert crash sweep against a PUBLIC document
 * store (plaintext pages, no enclave). If this also fails, the defect is in the
 * doc-insert recovery path generally, not CR5's enclave stamping. */
static uint64_t pub_store;

static void pub_doc_setup(void)
{
    cdb_header hh = settings();
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "pubdoccrash", &cfg, &hh));
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_db_create_store(&db, "plain", 5, CDB_MODEL_DOCUMENT, &pub_store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static cdb_status pub_doc_work(void)
{
    uint64_t entry = 0u;
    cdb_status s;
    if ((s = cdb_db_open(&db, &env, "pubdoccrash", &cfg, NULL)) != CDB_OK
        || (s = cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT)) != CDB_OK)
        return s;
    if ((s = cdb_doc_insert(&db, pub_store, "sum", 3, cs_body, cs_body_len, &entry)) != CDB_OK
        || (s = cdb_tx_commit(&db)) != CDB_OK)
        return s;
    return cdb_db_close(&db);
}

static void pub_doc_check(void)
{
    uint8_t body[256];
    char sum[64];
    size_t blen = 0u, slen = 0u;
    cdb_status s;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "pubdoccrash", &cfg, NULL));
    s = cdb_doc_get(&db, pub_store, 1u, 0u, body, sizeof body, &blen, sum, sizeof sum, &slen, NULL);
    TEST_ASSERT_TRUE_MESSAGE(s == CDB_OK || s == CDB_E_NOT_FOUND,
                             "recovered public document must be whole or absent");
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static void test_public_document_crash_sweep(void)
{
    const cdb_crash_mode modes[4] = { CDB_CRASH_DROP_UNSYNCED, CDB_CRASH_KEEP_PREFIX,
                                      CDB_CRASH_TORN, CDB_CRASH_REORDER };
    const size_t tears[3] = { 0, 30, 300 };
    uint64_t total, op, base;
    int m;

    cs_build_body();
    pub_doc_setup();
    base = fe.clock.ops;
    TEST_ASSERT_EQUAL_INT(CDB_OK, pub_doc_work());
    total = fe.clock.ops - base;
    cdb_faultenv_reboot(&fe);
    pub_doc_check();
    for (op = 1; op <= total; op++)
        for (m = 0; m < 4; m++) {
            size_t t, nt = modes[m] == CDB_CRASH_TORN ? 3 : 1;
            for (t = 0; t < nt; t++) {
                init_env();
                pub_doc_setup();
                cdb_faultenv_arm(&fe, op, modes[m], modes[m] == CDB_CRASH_KEEP_PREFIX ? 1 : 0,
                                 tears[t]);
                (void)pub_doc_work();
                cdb_faultenv_reboot(&fe);
                pub_doc_check();
            }
        }
}

/* ------------------------------------------------------ G2 refuse-writes */

#define G2_DAY_NS 86400000000000ULL

/* A small canonical cdb_value object body (spec 14.9.3). */
static size_t g2_body(uint8_t *buf, size_t cap, const char *s)
{
    cdb_value_writer w;
    cdb_value_writer_init(&w, buf, cap, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
    cdb_value_begin_object(&w);
    cdb_value_field(&w, 1);
    cdb_value_write_string(&w, s, strlen(s));
    cdb_value_end_object(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
    return cdb_value_writer_len(&w);
}

/* One document write attempt in its own transaction, expecting `want`. Each op is
 * isolated so a refusal on one cannot be mistaken for a poisoned transaction. */
#define G2_INSERT(store, body, len, want)                                                   \
    do {                                                                                     \
        uint64_t g2e = 0u;                                                                   \
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));            \
        TEST_ASSERT_EQUAL_INT((want), cdb_doc_insert(&db, (store), "s", 1, (body), (len), &g2e)); \
        TEST_ASSERT_EQUAL_INT(CDB_OK, (want) == CDB_OK ? cdb_tx_commit(&db) : cdb_tx_abort(&db)); \
    } while (0)

/* G2 (14.3.4): an enclave whose key rotation is overdue and whose response is
 * refuse-writes (2) rejects every document write, fail-closed, while still
 * serving reads; rotating the key (the remediation) restamps the timer and
 * writes resume. The red->green core of the gap. */
static void test_enclave_overdue_refuses_writes(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u, e1 = 0u;
    uint8_t body[128];
    size_t body_len, blen = 0u, slen = 0u;
    int64_t t0 = (int64_t)(1000ULL * G2_DAY_NS);

    setenv("CDB_TEST_ENC_V2",
           "22334455667788990011bbccddeeff0022334455667788990011bbccddeeff00", 1);
    body_len = g2_body(body, sizeof body, "payload");

    cdb_faultenv_set_time(&fe, 1, t0);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "g2refuse", &cfg, &h));
    /* Interval 10 days, response 2 = refuse-writes. */
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 10ULL * G2_DAY_NS, 2u, &enc));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_db_create_store_in_enclave(&db, "secrets", 7, CDB_MODEL_DOCUMENT, enc, &store));

    /* Not overdue yet: a write succeeds and gives an entry to target later. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_insert(&db, store, "s", 1, body, body_len, &e1));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));

    /* 11 days on. A reopen re-anchors the monotonic coord clock to the new time,
     * so the enclave is now overdue; response 2 still permits the open itself. */
    cdb_faultenv_set_time(&fe, 1, t0 + (int64_t)(11ULL * G2_DAY_NS));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "g2refuse", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, enc));

    /* Every document write is refused before staging. */
    G2_INSERT(store, body, body_len, CDB_E_SECURITY);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_E_SECURITY, cdb_doc_replace(&db, store, e1, "s", 1, body, body_len));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_abort(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_E_SECURITY, cdb_doc_delete(&db, store, e1));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_abort(&db));

    /* Reads are unaffected while overdue. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_get(&db, store, e1, 0u, out, sizeof out, &blen,
                                              summary_out, sizeof summary_out, &slen, NULL));

    /* Remediation: rotating the key restamps rotate_last, clearing overdue, so
     * writes resume. Without the in-memory reset this would stay refused. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_rotate_enclave_key(&db, enc, "env://CDB_TEST_ENC_V2"));
    G2_INSERT(store, body, body_len, CDB_OK);

    /* The reset is durable: reopen (still at t0+11d) and the remediation holds --
     * the record's rotate_last was persisted, not only the in-memory slot. Without
     * the catalog reset the reopened enclave would read as overdue again. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "g2refuse", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, enc));
    G2_INSERT(store, body, body_len, CDB_OK);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* The response threshold: a warn (1) enclave that is overdue still accepts writes
 * -- only >= 2 refuses. Pairs with the refuse-writes test to pin the boundary. */
static void test_enclave_overdue_warn_allows_writes(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u;
    uint8_t body[128];
    size_t body_len;
    int64_t t0 = (int64_t)(1000ULL * G2_DAY_NS);

    body_len = g2_body(body, sizeof body, "payload");
    cdb_faultenv_set_time(&fe, 1, t0);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "g2warn", &cfg, &h));
    /* Interval 10 days, response 1 = warn. */
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 10ULL * G2_DAY_NS, 1u, &enc));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_db_create_store_in_enclave(&db, "notes", 5, CDB_MODEL_DOCUMENT, enc, &store));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));

    /* Overdue after the reopen, but warn (1) does not refuse: the write succeeds. */
    cdb_faultenv_set_time(&fe, 1, t0 + (int64_t)(99ULL * G2_DAY_NS));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "g2warn", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, enc));
    G2_INSERT(store, body, body_len, CDB_OK);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* ADR-0028: an enclave's blob content hash is keyed by the STABLE per-enclave
 * blob-hash key (field 23), not the rotating per-version subkey. Two observable,
 * red->green consequences proven here:
 *  - Same content written before and after a key rotation hashes to the SAME ref
 *    (stable key). Under the superseded per-version scheme (ADR-0024) the second
 *    blob, written under version 2, would hash differently -- this assertion would
 *    be red.
 *  - A blob survives close + reopen: the stable key is unwrapped from the directory
 *    record on open, with no in-session version recovery, and the old-version blob
 *    still verifies and reads intact. */
static void test_enclave_blob_stable_hash(void)
{
    cdb_header h = settings();
    uint64_t enc = 0;
    cdb_blob_writer w;
    cdb_blob_reader r;
    cdb_blob_ref ref1, ref2;
    const char *doc = "ADR-0028 stable-hash blob content across an enclave key rotation.";
    size_t len = strlen(doc);
    char obuf[128];
    size_t n = 0;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "encblob", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));

    /* A blob written under key version 1. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_write_begin(&db, enc, blob_scratch, &w));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_write_chunk(&w, doc, len));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_write_end(&w, &ref1));
    TEST_ASSERT_TRUE(ref1.flags & 0x02u); /* enclave bit */

    /* Rotate to version 2 (random new key). */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_rotate_enclave_key(&db, enc, NULL));

    /* Same content after the rotation -> identical hash (stable blob-hash key).
     * Per-version keying (superseded) would make this differ. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_write_begin(&db, enc, blob_scratch, &w));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_write_chunk(&w, doc, len));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_write_end(&w, &ref2));
    TEST_ASSERT_EQUAL_MEMORY(ref1.hash, ref2.hash, CDB_CRYPTO_HASH_SIZE);

    /* The v1 blob still verifies after the rotation. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_read_begin(&db, enc, &ref1, blob_pagebuf, 1, &r));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_read_chunk(&r, obuf, sizeof obuf, &n));
    TEST_ASSERT_EQUAL_UINT64(len, n);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_read_end(&r));

    /* Close + reopen: the stable key is unwrapped from record field 23, so the
     * old-version blob still reads intact with no in-session derivation. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "encblob", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, enc));
    n = 0;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_read_begin(&db, enc, &ref1, blob_pagebuf, 1, &r));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_read_chunk(&r, obuf, sizeof obuf, &n));
    TEST_ASSERT_EQUAL_UINT64(len, n);
    obuf[n] = '\0';
    TEST_ASSERT_EQUAL_STRING(doc, obuf);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_blob_read_end(&r));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* A canonical one-field document body (spec 14.9.3) for the compaction tests. */
static size_t compact_body(uint8_t *buf, size_t cap, const char *s)
{
    cdb_value_writer w;
    cdb_value_writer_init(&w, buf, cap, CDB_ORDER_LITTLE, CDB_DECIMAL_COMPACT);
    cdb_value_begin_object(&w);
    cdb_value_field(&w, 1);
    cdb_value_write_string(&w, s, strlen(s));
    cdb_value_end_object(&w);
    TEST_ASSERT_EQUAL_INT(CDB_OK, w.error);
    return cdb_value_writer_len(&w);
}

/* S3b compaction (ADR-0029): a document written under each of three key versions,
 * then compacted, is re-encrypted to the current version so the two older versions
 * retire from both the directory record and the in-memory slot, while every document
 * still reads -- in-session and across a reopen. Red->green: neutering the
 * re-encryption write leaves old-version pages behind while their versions retire,
 * so the old documents become undecryptable and the reads go red. */
static void test_enclave_compaction(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u, store = 0u, a = 0u, b = 0u, c = 0u;
    uint8_t body[128];
    size_t body_len, blen = 0u, slen = 0u;
    cdb_enclave_info info;

    body_len = compact_body(body, sizeof body, "compaction-doc");

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "enccompact", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_db_create_store_in_enclave(&db, "s", 1, CDB_MODEL_DOCUMENT, enc, &store));

    /* Doc A under key version 1. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_insert(&db, store, "a", 1, body, body_len, &a));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    /* Rotate to v2, doc B. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_rotate_enclave_key(&db, enc, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_insert(&db, store, "b", 1, body, body_len, &b));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    /* Rotate to v3, doc C. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_rotate_enclave_key(&db, enc, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_insert(&db, store, "c", 1, body, body_len, &c));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));

    TEST_ASSERT_EQUAL_UINT32(3u, db.enclaves[0].key_version);
    TEST_ASSERT_TRUE(db.enclaves[0].kver_count >= 3u); /* holds v1, v2, v3 */

    /* Compact: re-encrypt every non-current page to v3, retire v1 and v2. */
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_db_compact_enclave(&db, enc, blob_pagebuf, sizeof blob_pagebuf));
    TEST_ASSERT_EQUAL_UINT32(1u, (uint32_t)db.enclaves[0].kver_count); /* only current remains */

    /* All three documents still read in-session (now under v3). */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_get(&db, store, a, 0u, out, sizeof out, &blen, summary_out,
                                              sizeof summary_out, &slen, NULL));
    TEST_ASSERT_EQUAL_MEMORY(body, out, body_len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_get(&db, store, b, 0u, out, sizeof out, &blen, summary_out,
                                              sizeof summary_out, &slen, NULL));
    TEST_ASSERT_EQUAL_MEMORY(body, out, body_len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_get(&db, store, c, 0u, out, sizeof out, &blen, summary_out,
                                              sizeof summary_out, &slen, NULL));
    TEST_ASSERT_EQUAL_MEMORY(body, out, body_len);

    /* The record retired v1 and v2: reopen, check the version table shrank, and every
     * document still decrypts under the single surviving version. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "enccompact", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_catalog_get_enclave(&db.catalog, enc, &info));
    TEST_ASSERT_EQUAL_UINT32(3u, info.cur_version);
    TEST_ASSERT_EQUAL_UINT32(1u, (uint32_t)info.version_count); /* v1 and v2 retired */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, enc));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_get(&db, store, a, 0u, out, sizeof out, &blen, summary_out,
                                              sizeof summary_out, &slen, NULL));
    TEST_ASSERT_EQUAL_MEMORY(body, out, body_len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_doc_get(&db, store, c, 0u, out, sizeof out, &blen, summary_out,
                                              sizeof summary_out, &slen, NULL));
    TEST_ASSERT_EQUAL_MEMORY(body, out, body_len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* S3b auto-on-cap: a key rotation that would overflow the bounded version table
 * auto-compacts (re-encrypt + retire) and then succeeds. Before S3b the rotation at
 * the cap returned CDB_E_OUT_OF_BUDGET; here many more rotations than the cap all
 * succeed, and the live version table stays within the bound. */
static void test_enclave_rotation_autocompacts_at_cap(void)
{
    cdb_header h = settings();
    uint64_t enc = 0u;
    unsigned i;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "encautocap", &cfg, &h));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &enc));
    for (i = 0; i < CDB_ENCLAVE_KEY_VERSIONS_MAX + 4u; i++)
        TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_rotate_enclave_key(&db, enc, NULL));
    TEST_ASSERT_TRUE(db.enclaves[0].kver_count <= CDB_ENCLAVE_KEY_VERSIONS_MAX);
    /* v1 at create + one per rotation. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(1u + CDB_ENCLAVE_KEY_VERSIONS_MAX + 4u),
                             db.enclaves[0].key_version);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

/* ------------------------------------------------------------ compaction sweep */

/* S3b compaction is a new multi-commit write sequence (a batch of page
 * re-encryptions, then one retire commit per old version). Crashing it at every
 * mutating op in every fault mode must leave the enclave consistent: because every
 * page is moved off a version BEFORE that version is retired, no live page is ever
 * left under a dropped key -- so recovery ALWAYS reads every document whole and
 * correct (compaction re-encrypts, it never drops data), and a re-compaction after
 * recovery completes (idempotent). The REORDER mode exposes a missing barrier. */
static uint64_t cmp_enc, cmp_store, cmp_a, cmp_b, cmp_c;

static void cmp_setup(void)
{
    cdb_header hh = settings();
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "enccompcrash", &cfg, &hh));
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_db_create_enclave(&db, "env://CDB_TEST_ENC", 0u, 0u, &cmp_enc));
    TEST_ASSERT_EQUAL_INT(
        CDB_OK, cdb_db_create_store_in_enclave(&db, "s", 1, CDB_MODEL_DOCUMENT, cmp_enc, &cmp_store));
    /* Three documents across three key versions, all durable: the sweep crashes the
     * compaction, not the inserts. */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_doc_insert(&db, cmp_store, "a", 1, cs_body, cs_body_len, &cmp_a));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_rotate_enclave_key(&db, cmp_enc, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_doc_insert(&db, cmp_store, "b", 1, cs_body, cs_body_len, &cmp_b));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_rotate_enclave_key(&db, cmp_enc, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_begin(&db, CDB_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_doc_insert(&db, cmp_store, "c", 1, cs_body, cs_body_len, &cmp_c));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_tx_commit(&db));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static cdb_status cmp_work(void)
{
    cdb_status s;
    if ((s = cdb_db_open(&db, &env, "enccompcrash", &cfg, NULL)) != CDB_OK
        || (s = cdb_db_open_enclave(&db, cmp_enc)) != CDB_OK)
        return s; /* db left open for the reboot */
    if ((s = cdb_db_compact_enclave(&db, cmp_enc, blob_pagebuf, sizeof blob_pagebuf)) != CDB_OK)
        return s;
    return cdb_db_close(&db);
}

static void cmp_read_one(uint64_t id)
{
    uint8_t body[256];
    char sum[64];
    size_t blen = 0u, slen = 0u;
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        CDB_OK,
        cdb_doc_get(&db, cmp_store, id, 0u, body, sizeof body, &blen, sum, sizeof sum, &slen, NULL),
        "compaction must not lose a document at any crash point");
    TEST_ASSERT_EQUAL_UINT64((uint64_t)cs_body_len, (uint64_t)blen);
    TEST_ASSERT_EQUAL_MEMORY(cs_body, body, blen);
}

static void cmp_check(void)
{
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open(&db, &env, "enccompcrash", &cfg, NULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_open_enclave(&db, cmp_enc));
    cmp_read_one(cmp_a);
    cmp_read_one(cmp_b);
    cmp_read_one(cmp_c);
    /* Idempotent: re-compacting after recovery completes and the data still reads. */
    TEST_ASSERT_EQUAL_INT(CDB_OK,
                          cdb_db_compact_enclave(&db, cmp_enc, blob_pagebuf, sizeof blob_pagebuf));
    cmp_read_one(cmp_a);
    cmp_read_one(cmp_c);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_db_close(&db));
}

static void test_enclave_compaction_crash_sweep(void)
{
    const cdb_crash_mode modes[4] = { CDB_CRASH_DROP_UNSYNCED, CDB_CRASH_KEEP_PREFIX,
                                      CDB_CRASH_TORN, CDB_CRASH_REORDER };
    const size_t tears[3] = { 0, 30, 300 };
    uint64_t total, op, base;
    unsigned runs = 0;
    int m;

    cs_build_body();
    cmp_setup();
    base = fe.clock.ops;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cmp_work());
    total = fe.clock.ops - base;
    {
        char msg[64];
        snprintf(msg, sizeof msg, "enclave compaction crash points: %u", (unsigned)total);
        TEST_MESSAGE(msg);
    }
    cdb_faultenv_reboot(&fe);
    cmp_check();

    for (op = 1; op <= total; op++) {
        for (m = 0; m < 4; m++) {
            size_t t, nt = modes[m] == CDB_CRASH_TORN ? 3 : 1;
            for (t = 0; t < nt; t++) {
                init_env();
                cmp_setup();
                cdb_faultenv_arm(&fe, op, modes[m], modes[m] == CDB_CRASH_KEEP_PREFIX ? 1 : 0,
                                 tears[t]);
                (void)cmp_work();
                cdb_faultenv_reboot(&fe);
                cmp_check();
                runs++;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT((unsigned)(total * 6u), runs);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_enclave_store_scope_guard);
    RUN_TEST(test_enclave_document_encrypted_at_rest);
    RUN_TEST(test_public_document_crash_sweep);
    RUN_TEST(test_enclave_document_crash_sweep);
    RUN_TEST(test_enclave_overdue_refuses_writes);
    RUN_TEST(test_enclave_overdue_warn_allows_writes);
    RUN_TEST(test_enclave_blob_stable_hash);
    RUN_TEST(test_enclave_compaction);
    RUN_TEST(test_enclave_rotation_autocompacts_at_cap);
    RUN_TEST(test_enclave_compaction_crash_sweep);
    return UNITY_END();
}
