/* Public consumer-API facade - implementation (ADR-0016, ADR-0017).
 *
 * The ONE translation unit that bridges the opaque public ABI
 * (include/combolite/cdb_db.h) to the internal engine (src/cdb_db.h). It is a
 * THIN, heap-backed wrapper: it allocates the opaque handle and the engine's
 * caller-owned buffers on the consumer's behalf, maps the minimal public
 * config to the internal one, and drives the existing cdb_db_ and cdb_tx_
 * entry points. It adds NO engine logic - no query/exec/compile/catalog/
 * enclave/blob surface (enforced by tools/check_no_engine_logic.sh). The
 * embeddable no-heap
 * core (ADR-0002) is unchanged; this layer is the separate heap-backed public
 * surface for consumers that can heap (ADR-0011/0016). */
#include "combolite/cdb_db.h" /* public: opaque cdb_conn, cdb_conn_config */

#include <stdlib.h>
#include <string.h>

#include "cdb_db.h"     /* internal: full struct cdb_db, cdb_db_config, cdb_db_open */
#include "cdb_doc.h"    /* cdb_doc_buffers_size */
#include "cdb_header.h" /* cdb_header, CDB_LAYOUT_ADDR64 */
#include "cdb_index.h"  /* cdb_index_work_size, cdb_index_entries_needed */
#include "cdb_pager.h"  /* cdb_pager_node, cdb_free_extent, zone page-log2 bounds */
#include "cdb_ts.h"     /* cdb_ts_work_size */

/* ------------------------------------------------------------- bounds */

#define CDB_FACADE_DEFAULT_PAGE_LOG2 12u /* 4 KiB pages */
#define CDB_FACADE_NODE_CAP 16u          /* pager cache slots (>= the pager's 10 floor) */
#define CDB_FACADE_FREE_CAP 2048u        /* in-memory free-extent entries */
#define CDB_FACADE_DEFAULT_RECORD 4096u  /* default largest record payload */
#define CDB_FACADE_MAX_RECORD (1u << 20) /* cap on record payload (DoS bound) */
#define CDB_FACADE_DEFAULT_OPEN 16u      /* default open-store cap */
#define CDB_FACADE_MAX_OPEN 4096u        /* cap on open-store cap (DoS bound) */
#define CDB_FACADE_RECORD_OVERHEAD 64u   /* record header before the payload */

/* Owned heap buffers, freed as a set on close or on any partial-open failure. */
#define CDB_FACADE_NBUF 16u

/* The opaque handle - defined ONLY here (ADR-0017). */
struct cdb_conn {
    cdb_db db;         /* the full internal engine struct */
    cdb_env env;       /* copied by value; env.ctx is consumer-owned */
    cdb_db_config cfg; /* points into the owned buffers below */
    void *owned[CDB_FACADE_NBUF];
    unsigned nowned;
    int alloc_failed; /* sticky: a tracked allocation failed during provisioning */
    long fault_at;    /* test-only: index of the facade_alloc call to fail; -1 = none */
    long fault_seen;  /* test-only: facade_alloc calls so far this open */
    int open;         /* 1 between a successful cdb_db_open and cdb_db_close */
};

/* --------------------------------------------------------- ABI version */

#define CDB_FACADE_STR_(x) #x
#define CDB_FACADE_STR(x) CDB_FACADE_STR_(x)

static const char cdb_facade_abi_version[] =
    CDB_FACADE_STR(CDB_ABI_VERSION_MAJOR) "." CDB_FACADE_STR(
        CDB_ABI_VERSION_MINOR) "." CDB_FACADE_STR(CDB_ABI_VERSION_PATCH);

const char *cdb_abi_version(void)
{
    return cdb_facade_abi_version;
}

/* ------------------------------------------------------------- helpers */

/* Test-only allocation-fault lever (adversarial / coverage): when the env var
 * CDB_FACADE_ALLOC_FAIL names an index, the facade_alloc call at that index
 * returns NULL as if malloc had failed, so the fail-closed + free-all path is
 * exercised deterministically. Never fires in production (env unset). */
static int facade_fault(cdb_conn *c)
{
    long i = c->fault_seen++;
    return (c->fault_at >= 0 && i == c->fault_at);
}

/* Tracked allocation: malloc n bytes, record the pointer for free-all, and
 * zero it. Returns NULL on malloc failure, an injected fault, a full owned
 * table, or a zero size (all defensive, fail-closed), and sets the sticky
 * alloc_failed flag. Never leaks: a NULL return leaves the handle freeable as
 * a set. */
static void *facade_alloc(cdb_conn *c, size_t n)
{
    void *p;
    if (c->nowned >= CDB_FACADE_NBUF || n == 0) {
        c->alloc_failed = 1;
        return NULL;
    }
    p = facade_fault(c) ? NULL : malloc(n);
    if (p == NULL) {
        c->alloc_failed = 1;
        return NULL;
    }
    memset(p, 0, n);
    c->owned[c->nowned++] = p;
    return p;
}

/* Releases every tracked buffer. Idempotent (clears the table). */
static void facade_free_owned(cdb_conn *c)
{
    unsigned i;
    for (i = 0; i < c->nowned; i++) {
        free(c->owned[i]);
        c->owned[i] = NULL;
    }
    c->nowned = 0;
}

/* Maps the public durability mirror to the engine's enum. Returns 0 on success
 * and writes *out; returns -1 for an unknown value (fail-closed). */
static int facade_map_durability(cdb_conn_durability in, cdb_durability *out)
{
    switch (in) {
    case CDB_CONN_DURABILITY_DEFAULT: *out = CDB_DURABILITY_DEFAULT; return 0;
    case CDB_CONN_DURABILITY_FULL: *out = CDB_DURABILITY_FULL; return 0;
    case CDB_CONN_DURABILITY_NORMAL: *out = CDB_DURABILITY_NORMAL; return 0;
    case CDB_CONN_DURABILITY_OFF: *out = CDB_DURABILITY_OFF; return 0;
    default: return -1;
    }
}

/* Sizes and allocates every engine caller-owned buffer this F0 build needs for
 * open/close/txn, filling c->cfg. Returns CDB_OK or a typed error (every
 * allocated byte stays tracked in c->owned for the caller to free). */
static cdb_status facade_provision(cdb_conn *c, const cdb_conn_config *cfg, unsigned page_log2)
{
    const size_t page = (size_t)1u << page_log2;
    size_t record_payload =
        (cfg->max_record_bytes != 0) ? cfg->max_record_bytes : CDB_FACADE_DEFAULT_RECORD;
    unsigned max_open =
        (cfg->max_open_stores != 0) ? cfg->max_open_stores : CDB_FACADE_DEFAULT_OPEN;
    size_t record_buf_size;
    size_t arena_size;
    size_t cat_bytes = cdb_index_work_size(page);
    size_t cat_entries = cdb_index_entries_needed(page);
    size_t doc_bytes = cdb_doc_buffers_size(page, 0);
    size_t ts_work_size = cdb_ts_work_size();

    /* Bound caller-influenced sizes (fail-closed DoS control). */
    if (record_payload > CDB_FACADE_MAX_RECORD) {
        return CDB_E_INVALID_ARG;
    }
    if (max_open > CDB_FACADE_MAX_OPEN) {
        return CDB_E_INVALID_ARG;
    }
    record_buf_size = record_payload + CDB_FACADE_RECORD_OVERHEAD;
    /* arena: 2 pages per node + two scratch pages (cdb_pager.h). */
    arena_size = ((size_t)CDB_FACADE_NODE_CAP * 2u + 2u) * page;

    c->cfg.pager.arena = facade_alloc(c, arena_size);
    c->cfg.pager.arena_size = arena_size;
    c->cfg.pager.nodes = facade_alloc(c, (size_t)CDB_FACADE_NODE_CAP * sizeof(cdb_pager_node));
    c->cfg.pager.node_cap = CDB_FACADE_NODE_CAP;
    c->cfg.pager.free_list = facade_alloc(c, (size_t)CDB_FACADE_FREE_CAP * sizeof(cdb_free_extent));
    c->cfg.pager.free_cap = CDB_FACADE_FREE_CAP;

    c->cfg.record_buf = facade_alloc(c, record_buf_size);
    c->cfg.record_buf_size = record_buf_size;

    c->cfg.catalog_work.bytes = facade_alloc(c, cat_bytes);
    c->cfg.catalog_work.bytes_size = cat_bytes;
    c->cfg.catalog_work.entries = facade_alloc(c, cat_entries * sizeof(cdb_index_entry));
    c->cfg.catalog_work.entries_cap = cat_entries;
    c->cfg.catalog_page = facade_alloc(c, page);

    c->cfg.doc_buffers = facade_alloc(c, doc_bytes);

    c->cfg.ts_buffers = facade_alloc(c, 3u * page);
    c->cfg.ts_work = facade_alloc(c, ts_work_size);
    c->cfg.ts_work_size = ts_work_size;

    c->cfg.max_open = max_open;

    /* A single sticky flag means any one tracked allocation failed; the owned
     * table still holds whatever succeeded, so the caller frees it as a set. */
    if (c->alloc_failed) {
        return CDB_E_OUT_OF_BUDGET;
    }
    return CDB_OK;
}

/* ------------------------------------------------------------- lifecycle */

cdb_status cdb_conn_open(cdb_conn **out, const cdb_env *env, const char *base,
                         const cdb_conn_config *cfg)
{
    cdb_conn_config local;
    cdb_conn *c;
    cdb_durability dur;
    unsigned page_log2;
    cdb_status st;
    cdb_header header;
    const cdb_header *create = NULL;

    if (out == NULL) {
        return CDB_E_INVALID_ARG;
    }
    *out = NULL;
    if (env == NULL || base == NULL) {
        return CDB_E_INVALID_ARG;
    }

    if (cfg != NULL) {
        local = *cfg;
    } else {
        memset(&local, 0, sizeof local);
    }

    page_log2 = (local.page_log2 != 0) ? local.page_log2 : CDB_FACADE_DEFAULT_PAGE_LOG2;
    if (page_log2 < CDB_PAGER_ZONE_PAGE_LOG2_MIN || page_log2 > CDB_PAGER_ZONE_PAGE_LOG2_MAX) {
        return CDB_E_INVALID_ARG;
    }
    if (facade_map_durability(local.durability, &dur) != 0) {
        return CDB_E_INVALID_ARG;
    }

    {
        /* Test-only: CDB_FACADE_HANDLE_FAIL forces the handle malloc to fail so
         * the fail-closed branch below is exercised; never set in production. */
        const char *hf = getenv("CDB_FACADE_HANDLE_FAIL");
        c = (hf != NULL) ? NULL : malloc(sizeof *c);
    }
    if (c == NULL) {
        return CDB_E_OUT_OF_BUDGET;
    }
    memset(c, 0, sizeof *c);
    c->env = *env;
    {
        /* Test-only allocation-fault index for facade_alloc (see facade_fault). */
        const char *af = getenv("CDB_FACADE_ALLOC_FAIL");
        c->fault_at = (af != NULL) ? strtol(af, NULL, 10) : -1;
    }

    st = facade_provision(c, &local, page_log2);
    if (st != CDB_OK) {
        facade_free_owned(c);
        free(c);
        return st;
    }
    c->cfg.durability = dur;

    if (local.create != 0) {
        memset(&header, 0, sizeof header);
        header.order = CDB_ORDER_LITTLE;
        header.layout_flags = CDB_LAYOUT_ADDR64;
        header.default_page_log2 = (uint8_t)page_log2;
        memset(header.db_id, 0x5A, sizeof header.db_id);
        create = &header;
    }

    st = cdb_db_open(&c->db, &c->env, base, &c->cfg, create);
    if (st != CDB_OK) {
        /* Fail-closed: nothing half-built escapes; release every owned byte. */
        facade_free_owned(c);
        free(c);
        return st;
    }
    c->open = 1;

    /* Chaos lever (red->green): when CDB_FACADE_CHAOS is set, mis-map a clean
     * open to a typed error after a proper close, so the round-trip test goes
     * red with no leak. Build/test-only; never a production code path. */
    if (getenv("CDB_FACADE_CHAOS") != NULL) {
        (void)cdb_db_close(&c->db);
        facade_free_owned(c);
        free(c);
        return CDB_E_STATE;
    }

    *out = c;
    return CDB_OK;
}

cdb_status cdb_conn_close(cdb_conn *c)
{
    cdb_status st;
    if (c == NULL || !c->open) {
        return CDB_E_INVALID_ARG;
    }
    c->open = 0;
    st = cdb_db_close(&c->db);
    facade_free_owned(c);
    free(c);
    return st;
}

/* --------------------------------------------------------- transactions */

cdb_status cdb_conn_tx_begin(cdb_conn *c, cdb_conn_durability durability)
{
    cdb_durability dur;
    if (c == NULL || !c->open) {
        return CDB_E_INVALID_ARG;
    }
    if (facade_map_durability(durability, &dur) != 0) {
        return CDB_E_INVALID_ARG;
    }
    return cdb_tx_begin(&c->db, dur);
}

cdb_status cdb_conn_tx_commit(cdb_conn *c)
{
    if (c == NULL || !c->open) {
        return CDB_E_INVALID_ARG;
    }
    return cdb_tx_commit(&c->db);
}

cdb_status cdb_conn_tx_abort(cdb_conn *c)
{
    if (c == NULL || !c->open) {
        return CDB_E_INVALID_ARG;
    }
    return cdb_tx_abort(&c->db);
}
