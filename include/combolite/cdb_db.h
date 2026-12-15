/* Public consumer-API facade for db-combolite (ADR-0016, ADR-0017).
 *
 * THE versioned, opaque C ABI external applications pin to embed combolite
 * without reaching into src/ internals. In-tree siblings keep direct-src
 * consumption (ADR-0012); this header is strictly for external consumers.
 *
 * Scope at F0 (ADR-0017): environment, open/close, transaction bracketing,
 * and the ABI version contract. CMBQL / row iteration / any other engine
 * surface is F1+ and NOT exposed here.
 *
 * Boundary contract (fail-closed, enforced by tools/check_opaque_boundary.sh):
 *   - this header includes ONLY other public combolite/ headers, never a
 *     private engine header, and names no private engine type;
 *   - cdb_conn is an opaque, incomplete type here - its definition lives only
 *     in the facade translation unit (src/cdb_db_facade.c);
 *   - every function returns a typed cdb_status; output params are meaningful
 *     only on CDB_OK. */
#ifndef COMBOLITE_CDB_DB_H
#define COMBOLITE_CDB_DB_H

#include <stddef.h>

#include "combolite/cdb_common.h"
#include "combolite/cdb_env.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------- ABI version */

/* Semantic version of this ABI. Consumers pin it; within a major, changes are
 * additive-only. The combined CDB_ABI_VERSION is a single integer for compile-
 * time comparisons (e.g. #if CDB_ABI_VERSION >= 10100). Pair it with the
 * runtime cdb_abi_version() below to detect a compile-vs-link skew. */
#define CDB_ABI_VERSION_MAJOR 0
#define CDB_ABI_VERSION_MINOR 1
#define CDB_ABI_VERSION_PATCH 0
#define CDB_ABI_VERSION \
    ((CDB_ABI_VERSION_MAJOR * 10000) + (CDB_ABI_VERSION_MINOR * 100) + CDB_ABI_VERSION_PATCH)

/* The ABI version of the LINKED library, as the string "MAJOR.MINOR.PATCH"
 * (e.g. "0.1.0"). Compare against the CDB_ABI_VERSION_* macros the consumer
 * compiled with to catch a header/library mismatch at startup. The returned
 * string is static storage: do not free or modify it. */
const char *cdb_abi_version(void);

/* ----------------------------------------------------------- open config */

/* Durability for a transaction or the connection default (public mirror of the
 * engine's levels; maps 1:1 without exposing the internal type). */
typedef enum cdb_conn_durability {
    CDB_CONN_DURABILITY_DEFAULT = 0, /* use the connection / database setting */
    CDB_CONN_DURABILITY_FULL,        /* acknowledged after the commit barrier */
    CDB_CONN_DURABILITY_NORMAL,      /* barriers every N commits */
    CDB_CONN_DURABILITY_OFF          /* barriers only at reconciliation */
} cdb_conn_durability;

/* Minimal open configuration. Every field zero-initialized takes a safe
 * default, so `cdb_conn_config cfg = {0};` is a valid, conservative config.
 * The facade sizes and owns every engine buffer internally; this struct does
 * NOT expose the internal engine configuration layout, so that layout stays
 * free to evolve without breaking the ABI (ADR-0017). */
typedef struct cdb_conn_config {
    unsigned create;                /* nonzero: create the database if absent */
    unsigned page_log2;             /* page-size class; 0 => default, else bounded 9..16 */
    cdb_conn_durability durability; /* default level; 0 => DEFAULT */
    unsigned max_open_stores;       /* cap on concurrently open stores; 0 => a default */
    size_t max_record_bytes;        /* largest record payload; 0 => a default */
} cdb_conn_config;

/* ------------------------------------------------------------- lifecycle */

/* An opaque connection to one database. Allocated by cdb_conn_open, released
 * by cdb_conn_close. The definition is private to the facade; consumers hold
 * only the pointer. */
typedef struct cdb_conn cdb_conn;

/* Opens (or, when cfg->create is set, creates then opens) the database at
 * `base` and allocates a connection into *out. On success *out is a live
 * handle and the return is CDB_OK. On ANY failure *out is left NULL, every
 * byte the facade allocated is released, and the typed cdb_status is returned
 * (fail-closed, owner-bound: no half-built handle ever escapes).
 *
 * env must be a valid environment whose ctx outlives the connection (it is
 * copied by value, but its ctx is consumer-owned). `base` is handed to the
 * engine, which enforces its own path-length bound.
 *
 * CDB_E_INVALID_ARG: out, env or base is NULL, or page_log2 is out of range.
 * CDB_E_OUT_OF_BUDGET: a required allocation failed, or the config asked for
 * more than the facade will provision. Other codes propagate from the engine
 * (e.g. CDB_E_NOT_FOUND when the database is absent and cfg->create is 0). */
cdb_status cdb_conn_open(cdb_conn **out, const cdb_env *env, const char *base,
                         const cdb_conn_config *cfg);

/* Closes the connection and frees it. Returns CDB_OK on a clean close, or the
 * engine's status if the final reconciliation reported one (the handle is
 * still freed). cdb_conn_close(NULL) is a safe no-op returning
 * CDB_E_INVALID_ARG. After a successful close the handle is invalid; null your
 * pointer and do not reuse it (double-close on a live pointer is a use-after-
 * free in the consumer, exactly as with fclose). */
cdb_status cdb_conn_close(cdb_conn *c);

/* --------------------------------------------------------- transactions */

/* Begin / commit / abort a transaction. Thin pass-throughs to the engine; the
 * engine's cdb_status is returned unchanged. One transaction at a time per
 * connection. A NULL connection, or an unknown durability, gives
 * CDB_E_INVALID_ARG. */
cdb_status cdb_conn_tx_begin(cdb_conn *c, cdb_conn_durability durability);
cdb_status cdb_conn_tx_commit(cdb_conn *c);
cdb_status cdb_conn_tx_abort(cdb_conn *c);

#ifdef __cplusplus
}
#endif

#endif /* COMBOLITE_CDB_DB_H */
