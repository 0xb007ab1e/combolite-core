# 18. F1 facade — CMBQL query submission, typed parameter binding, streaming row iteration

Date: 2026-12-14

## Status

Proposed (human review)

Inherits ADR-0016/0017's required human sign-off: the public consumer ABI is a
long-lived external contract, so each concrete slice lands only with human
review. F1 adds the first *data-reading* surface and is additive over F0.

## Context

ADR-0016 decided a public, versioned, opaque **C ABI facade**
(`combolite/cdb_db.h`) over the verified core; ADR-0017 shipped **slice F0** — the
skeleton (environment, open/close, transaction bracketing, dual-form version),
explicitly deferring CMBQL and row iteration to F1. External consumers (an
external Rust app, JEV's memory layer) cannot do useful work with open/close
alone; they need to **run a query and read rows** through the stable surface.

This ADR records **slice F1**: CMBQL query submission, typed parameter binding,
caller-driven streaming row iteration, and typed public column access — all over
the same opacity, still a **thin, heap-backed pass-through** that drives the
engine's existing primitives. The core (`src/` engine) is **not** modified.

The query call is an **untrusted-input boundary** (caller-supplied CMBQL text +
parameter values crossing from a possibly hostile external consumer into the
engine), so the design is driven by a STRIDE pass:

| STRIDE | Threat at the F1 boundary | Mitigation |
|---|---|---|
| **S**poofing | — | The query runs on the connection's own `cdb_db`; the facade opens no side channel. |
| **T**ampering / injection | Malformed or crafted CMBQL executing garbage; string-built injection | CMBQL is **compiled, never string-built**: a malformed query returns a typed `cdb_query_error` and never executes. User data is bound as **typed parameters** (`cdb_query_bind`), never interpolated into text. |
| **R**epudiation | — | Inherits the engine's audit path; the facade adds no bypass. |
| **I**nformation disclosure | A diagnostic echoing row/parameter data; a column view outliving its backing memory | `cdb_query_error.message` carries only the compiler's positional text (bounded, NUL-terminated, no row/parameter bytes). Column `data`/`len` are **borrows valid only until the next advance/close** (documented; copy before closing). The engine's at-rest crypto / enclave access-control is inherited, never bypassed. |
| **D**enial of service | Oversize query text, unbounded wire, full-result buffering, parameter/handle floods | Hard bounds, all fail-closed: `MAX_QUERY_TEXT` (64 KiB), `QUERY_WIRE_CAP`, `EXEC_SCRATCH_CAP`, `MAX_PARAMS` (32), `MAX_QUERIES` (64). The result set is **streamed** one row at a time — the facade never materializes it. |
| **E**levation of privilege | The facade reaching past the engine's access/crypto | The facade calls only the engine query primitives on the connection's `cdb_db`; the no-engine-logic gate keeps it from growing a parallel engine path. |

## Decision

- **Opaque `cdb_query` handle, facade-allocated.** Forward-declared in the public
  header; its definition (owning the compiled wire plan, executor scratch, bound
  parameters, an embedded cursor, and exactly **one** current row) lives only in
  `src/cdb_db_facade.c`. Consumers hold only the pointer.
- **Submit = compile, then (lazily) open.** `cdb_conn_query` compiles the CMBQL
  text with `cdb_compile_query` against the connection's catalog into a
  facade-owned wire buffer; the executor cursor is opened lazily on the first
  `cdb_query_next`, so `cdb_query_bind` can run between submit and iteration. A
  compile error maps the internal diagnostic to a **public** `cdb_query_error`
  (typed code + 1-based position + bounded message) **without** exposing the
  internal layout; fail-closed: `*out` is NULL and all partial state is freed.
- **Typed parameter binding.** `cdb_query_bind` (COMPILED state only; after
  iteration starts → `CDB_E_STATE`) binds a public `cdb_value` as a typed
  parameter into the facade's internal parameter array — user data is **never**
  interpolated into query text.
- **Streaming iteration + typed public columns.** `cdb_query_next` advances the
  stream one row at a time (`*has_row = 0` at EOF). `cdb_query_column_count` +
  `cdb_query_column` expose the current row's columns as the already-public
  `cdb_value_type` + a borrowed byte view (variable types: decoded payload; fixed
  scalars: the whole encoded value, decodable with `cdb_value_read`). The internal
  row/field structs **never** cross the ABI.
- **Guarded close, connection-bounded lifetime.** `cdb_query_close` closes the
  cursor and frees the wire/scratch/parameter buffers; the thin handle struct is
  retained (and reused in place) by a bounded per-connection query **registry**,
  so a double-close is a guarded no-op (`CDB_E_INVALID_ARG`), never a
  use-after-free. `cdb_conn_close` reclaims any query left open.
- **Additive ABI.** Every F0 symbol/signature/struct is byte-for-byte unchanged;
  only new symbols are added. `CDB_ABI_VERSION_MINOR` is bumped **1 → 2**
  (`cdb_abi_version()` → `"0.2.0"`).
- **Gates strengthened, not weakened.** `tools/check_no_engine_logic.sh` (and its
  in-process mirror) replaces the blanket `cdb_exec_`/`cdb_compile`/`cdb_eval_`
  bans with an **allow-list** of exactly the F1 primitives (`cdb_compile_query`,
  `cdb_exec_open`/`next`/`close`) while keeping every real engine operation
  forbidden (the bundled `cdb_db_query`, the evaluation functions, the exec
  helpers, table DDL/DML, data-mutation/enclave/blob/crdt/reconcile/trigger).
  `tools/check_opaque_boundary.sh` adds the internal row/cursor/compile/param
  types to the public-header forbidden set. A `CDB_FACADE_QUERY_CHAOS` lever
  (truncate a column view) and a `CDB_FACADE_QUERY_OPEN_FAIL` lever (force an
  open failure) give red→green and fail-closed-leak-freedom proofs.

## Alternatives

- **Typed public column accessors vs returning the internal row struct.**
  *Chosen: typed accessors* (`cdb_query_column` → public `cdb_value_type` + a
  borrowed byte view). *Rejected: returning `cdb_exec_row`/`cdb_exec_field`* — it
  would leak an internal, evolving layout across the ABI, breaking opacity exactly
  as exposing `cdb_db_config` would have in F0.
- **Compiled-text-only vs parameterized submit.** *Chosen: parameterized.* The
  core already supports bound parameters (`cdb_exec_open(..., params, n_params,
  ...)`), so F1 ships `cdb_query_bind` — user data is bound as typed parameters,
  never interpolated into query text. There is **no** deferred parameter-binding
  gap: the injection-safe path exists in F1, not a follow-up. (Had the core had no
  parameter facility, F1 would have shipped the compiled-text path and flagged
  binding as a required follow-up rather than pretend interpolation is safe.)
- **Bundled `cdb_db_query` vs split `cdb_compile_query` + `cdb_exec_open`.**
  *Chosen: the split primitives.* Binding parameters *after* submit requires
  compile and cursor-open to be separable, and driving the primitives (not the
  bundled entry) keeps the facade thin and the no-engine-logic allow-list precise.
  *Rejected: `cdb_db_query`* — it couples compile+open and stays on the forbidden
  list.
- **Stream via caller-driven `cdb_query_next` vs materialize the whole result.**
  *Chosen: stream.* One row is held at a time; the caller drives iteration, so the
  facade never buffers the result set — a natural DoS bound (memory is O(1) in the
  result size) and lower latency to first row. *Rejected: materialization* — it
  would add an unbounded buffer on an untrusted boundary.
- **Query lifetime — free the handle on close vs a connection-bounded registry.**
  *Chosen: a bounded per-connection registry that retains + reuses the handle
  struct in place.* It makes a double-close a guarded no-op (no use-after-free)
  and guarantees a query never outlives its connection, at the cost of a small,
  bounded (`MAX_QUERIES`) handle table. *Rejected: `free` on close* — a stale
  re-close would be a use-after-free in the consumer.
- **Diagnostic message — raw internal `cdb_compile_error` vs a mapped public
  struct.** *Chosen: a public `cdb_query_error`* with a typed code, 1-based
  position, and a bounded message carrying only the compiler's positional text —
  so the internal diagnostic layout stays free to evolve and no row/parameter data
  can leak through the message.

## Consequences

- External consumers can now **run a query and read typed rows** through the
  stable, opaque surface: submit → (bind) → stream → read columns → close, with
  injection-safe parameters and fail-closed bounds. This unblocks downstream
  consumers (an external Rust app, JEV's memory layer).
- The facade becomes **query-capable**: `facade_provision` now also allocates the
  caller-owned document-staging, index-staging, and table buffers a scan needs
  (still buffer provisioning, not engine logic). The embeddable no-heap core and
  siblings' direct-`src/` path are unchanged (ADR-0002/0011/0012).
- The internal row/cursor/compile/parameter layouts stay free to evolve; only the
  opaque `cdb_query`, the public `cdb_query_error`, and the public `cdb_value`
  column surface are frozen into the ABI (bumped to `0.2.0`, additive).
- The two boundary gates are strengthened (a precise allow-list + an extended
  forbidden set) and chaos-validated; they must stay green like any other gate.
- **Deferred to a later slice (F2+):** named-parameter ergonomics beyond index
  binding, a column-name accessor, cursor reset/re-execute on the public surface,
  and the symbol-versioning *mechanism* (linker version scripts) from ADR-0017.

## References

- ADR-0016 (public consumer embedding/query API), ADR-0017 (F0 skeleton),
  ADR-0011 (opaque public facade), ADR-0012 (dual-build core & direct consumption),
  ADR-0002 (no-heap caller-owned memory model).
- `~/.claude/rules/topic-deterministic-gates.md` (the boundary gates as
  fail-closed, chaos-validated teeth), `std-owasp-proactive` / `std-cwe`
  (injection-safe parameterization, input bounds).
