/* Public consumer-API facade for db-combolite (ADR-0016, ADR-0017).
 *
 * THE versioned, opaque C ABI external applications pin to embed combolite
 * without reaching into src/ internals. In-tree siblings keep direct-src
 * consumption (ADR-0012); this header is strictly for external consumers.
 *
 * Scope at F0 (ADR-0017): environment, open/close, transaction bracketing,
 * and the ABI version contract.
 * Scope at F1 (ADR-0018): CMBQL query submission (compiled, never string-built),
 * typed parameter binding, caller-driven streaming row iteration, and typed
 * public column access - all over the same opaque, versioned boundary. No
 * internal engine row, cursor, compile-diagnostic or parameter type crosses it;
 * only the opaque cdb_query handle, the public cdb_query_error, and the public
 * cdb_value column surface do. Any further engine surface is F2+ and NOT here.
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
#include <stdint.h>

#include "combolite/cdb_common.h"
#include "combolite/cdb_env.h"
#include "combolite/cdb_value.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------- ABI version */

/* Semantic version of this ABI. Consumers pin it; within a major, changes are
 * additive-only. The combined CDB_ABI_VERSION is a single integer for compile-
 * time comparisons (e.g. #if CDB_ABI_VERSION >= 10100). Pair it with the
 * runtime cdb_abi_version() below to detect a compile-vs-link skew. */
#define CDB_ABI_VERSION_MAJOR 0
/* MINOR bumped 1 -> 2 for the additive F1 query/iteration surface (ADR-0018):
 * every F0 symbol, signature and struct is byte-for-byte unchanged; only new
 * symbols are added, so the change is additive within major 0. */
#define CDB_ABI_VERSION_MINOR 2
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

/* ----------------------------------------------------- CMBQL query (F1) */

/* An opaque, compiled-and-executing query. Allocated by cdb_conn_query, released
 * by cdb_query_close. It owns the compiled wire plan, the streaming cursor, the
 * bound parameters and exactly one row of result at a time (no full-result-set
 * materialization). The definition is private to the facade; consumers hold only
 * the pointer. A query does not outlive its connection: cdb_conn_close releases
 * any query still open on the connection. */
typedef struct cdb_query cdb_query;

/* Bytes (including the NUL) of a cdb_query_error diagnostic message. */
#define CDB_QUERY_ERR_MSG_CAP 128u

/* A public compile/submit diagnostic. It maps the engine's internal compile
 * error WITHOUT exposing that layout: a typed status, a 1-based line/column
 * position (0 when not applicable), and a bounded, NUL-terminated message. The
 * message carries ONLY the compiler's positional text - never row data, bound
 * parameter values, or any secret. A zeroed struct is a valid "no error" state. */
typedef struct cdb_query_error {
    cdb_status code;                     /* the typed compile/open status */
    uint32_t line;                       /* 1-based source line; 0 if unknown */
    uint32_t column;                     /* 1-based source column; 0 if unknown */
    char message[CDB_QUERY_ERR_MSG_CAP]; /* bounded, NUL-terminated diagnostic */
} cdb_query_error;

/* Submits a CMBQL query. The text is COMPILED against the connection's catalog
 * into a facade-owned wire plan (it is never string-built into an engine call);
 * a malformed query is rejected with a typed error and never executes. On
 * success *out is a live query handle in the COMPILED state and CDB_OK is
 * returned; bind parameters (cdb_query_bind) then iterate (cdb_query_next).
 *
 * Fail-closed and owner-bound: on ANY error *out is left NULL, every byte the
 * facade allocated is released, and the typed status is returned - no half-built
 * handle escapes. When err is non-NULL it is filled on a compile error (and
 * zeroed on success); pass NULL to ignore the diagnostic.
 *
 * CDB_E_INVALID_ARG: c, cmbql or out is NULL, len is 0, or len exceeds the
 * facade's query-text bound (a DoS control). CDB_E_OUT_OF_BUDGET: an allocation
 * failed or the connection's query table is full. Other codes (and *err)
 * propagate from the compiler on a malformed query. */
cdb_status cdb_conn_query(cdb_conn *c, const char *cmbql, size_t len, cdb_query **out,
                          cdb_query_error *err);

/* Binds one typed parameter to a query placeholder BEFORE iteration begins (the
 * query must be in the COMPILED state - calling after the first cdb_query_next
 * returns CDB_E_STATE). User data is bound as a TYPED parameter, never
 * interpolated into query text, so an external caller cannot inject CMBQL. index
 * is the 0-based placeholder ($0, $1, ...); name (with name_len) binds a named
 * placeholder, or pass NULL/0 for index-only. value is the public cdb_value to
 * bind (build it with the public cdb_value writer + cdb_value_read, or populate
 * a scalar directly); its bytes are copied into the query, but for variable-size
 * values (strings, blobs, ...) the referenced payload must outlive the query.
 *
 * CDB_E_INVALID_ARG: q or value is NULL, or name is NULL with a nonzero name_len.
 * CDB_E_STATE: the query already began iterating. CDB_E_OUT_OF_BUDGET: the
 * query's parameter table is full (a DoS bound). */
cdb_status cdb_query_bind(cdb_query *q, uint32_t index, const char *name, size_t name_len,
                          const cdb_value *value);

/* Advances the result stream by one row. On the first call the cursor is opened
 * lazily (so binds can precede it). On CDB_OK, *has_row is 1 when a row is now
 * current (read it with the column accessors below) or 0 at end-of-stream. One
 * row is held at a time - the facade never buffers the whole result set.
 *
 * CDB_E_INVALID_ARG: q or has_row is NULL. CDB_E_STATE: the query is closed.
 * Other codes propagate from the executor (and leave *has_row 0). */
cdb_status cdb_query_next(cdb_query *q, int *has_row);

/* Number of columns in the current row (valid only after cdb_query_next set
 * *has_row to 1). Returns 0 if q is NULL or no row is current. */
size_t cdb_query_column_count(const cdb_query *q);

/* Reads column i of the current row as a typed, borrowed value. On CDB_OK:
 *   *kind is the public value type (CDB_TYPE_*);
 *   *data / *len are a borrowed view of the value's bytes - for variable-size
 *     types (string, binary, ...) the decoded payload; for fixed scalars the
 *     whole encoded value, decodable with cdb_value_read. The borrow is valid
 *     only until the next cdb_query_next or cdb_query_close; copy it out before
 *     advancing or closing. No internal row/field struct crosses this boundary.
 * A NULL out-pointer among kind/data/len is simply not written.
 *
 * CDB_E_INVALID_ARG: q is NULL. CDB_E_STATE: no row is current (EOF or not yet
 * advanced). CDB_E_NOT_FOUND: i is past the last column. */
cdb_status cdb_query_column(const cdb_query *q, size_t i, cdb_value_type *kind, const void **data,
                            size_t *len);

/* Closes a query: the streaming cursor is closed and the wire/scratch/parameter
 * buffers and the handle are freed; the handle is unlinked from its connection.
 * A double close is guarded (returns CDB_E_INVALID_ARG, never a use-after-free).
 * cdb_query_close(NULL) is a safe no-op returning CDB_E_INVALID_ARG. */
cdb_status cdb_query_close(cdb_query *q);

#ifdef __cplusplus
}
#endif

#endif /* COMBOLITE_CDB_DB_H */
