# 17. F0 consumer-facade skeleton — heap-backed handle, minimal public config, dual-form version

Date: 2026-12-14

## Status

Proposed (human review)

Inherits ADR-0016's required human sign-off: the public consumer ABI is a
long-lived external contract, so its first concrete slice lands only with human
review (as 0016 did).

## Context

ADR-0016 decided a public, versioned, opaque **C ABI facade** (`combolite/cdb_db.h`)
over the verified core so **external** applications can embed combolite through a
stable surface, while in-tree siblings keep direct-`src/` consumption (ADR-0012).
The embeddable core is no-heap / caller-owned (ADR-0002); the facade is the
separate **heap-backed** public layer for consumers that can heap (ADR-0011/0016).

This ADR records the decisions for **slice F0** — the facade *skeleton*:
environment, open/close, transaction bracketing, and the ABI version contract.
It deliberately excludes CMBQL, row iteration, and every other engine surface
(F1+). Open questions F0 had to settle: the handle-ownership model, the shape of
the public open config, the form of the version query, and where the
opaque-boundary check lives.

## Decision

- **Opaque handle, facade-allocated.** `cdb_conn` is forward-declared in the
  public header; its definition (`struct cdb_conn { cdb_db db; cdb_env env;
  cdb_db_config cfg; void *owned[...]; ... }`) lives only in `src/cdb_db_facade.c`.
  `cdb_conn_open` `malloc`s the handle and every engine caller-owned buffer, maps
  the public config to the internal `cdb_db_config`, and calls `cdb_db_open`.
- **Minimal public config.** A small `cdb_conn_config` (create flag, page_log2,
  durability, open-store cap, max record bytes) — zero-initialized fields take
  safe defaults. The internal engine-config layout is **not** exposed.
- **Version in two forms.** Compile-time `CDB_ABI_VERSION_MAJOR/MINOR/PATCH`
  (+ a combined `CDB_ABI_VERSION`) **and** a runtime `const char *cdb_abi_version(void)`
  returning the linked library's version, so a consumer can detect compile-vs-link
  skew. Initial version `0.1.0`.
- **Fail-closed + RAII.** NULL `out`/`env`/`base` or an out-of-range config gives
  `CDB_E_INVALID_ARG`; any partial-open failure frees every allocated byte, leaves
  `*out` NULL, and returns the typed `cdb_status` — no half-built handle escapes.
  `cdb_conn_close(NULL)` is a guarded no-op; after a successful close the handle
  is freed (null-the-handle idiom for double-close, as with `fclose`).
- **Thin pass-through only.** Transactions delegate to `cdb_tx_begin/commit/abort`;
  the engine `cdb_status` is returned unchanged. The facade adds **no** engine
  logic.
- **Committed boundary gates.** `tools/check_opaque_boundary.sh` (the public
  header includes only `combolite/` headers and names no private engine type) and
  `tools/check_no_engine_logic.sh` (the facade `.c` calls only engine entry
  points) are wired into `scripts/check.sh` and mirrored in-process by
  `tests/test_facade_opaque.c`. A `CDB_FACADE_CHAOS` lever makes the round-trip
  test go red (red→green proof); test-only allocation-fault levers exercise the
  fail-closed free-all paths.

## Alternatives

- **Handle ownership — caller-provided `cdb_conn` storage vs facade-`malloc`'d.**
  *Chosen: facade-malloc.* External consumers can heap, and a facade-owned handle
  gives a single, simple owner-bound lifetime (open allocates, close frees).
  *Rejected caller-storage:* it would re-expose `sizeof(struct cdb_conn)` (hence
  the internal `cdb_db`) across the ABI, breaking opacity and freezing the layout.
- **Config surface — expose `cdb_db_config` publicly vs a minimal public config.**
  *Chosen: minimal `cdb_conn_config`.* The internal config is large, buffer-heavy,
  and will evolve; publishing it would freeze the internal layout into the ABI.
  The minimal struct carries only what open needs; the facade sizes/owns buffers.
- **Version — macro-only vs macro + runtime query.** *Chosen: both.* Macros alone
  give only the compile-time value; a runtime query of the *linked* library is what
  detects a header/library mismatch. Both together cover compile- and link-time.
- **Opaque-boundary check — committed fail-closed gates vs convention-only.**
  *Chosen: committed `tools/*.sh` greps wired into `scripts/check.sh` + a mirrored
  ctest.* A prose convention is unenforced and drifts; a deterministic gate that
  fails closed (and is chaos-validated to go red) keeps the boundary real
  (`topic-deterministic-gates`).
- **Durability — reuse the internal `cdb_durability` enum vs a public mirror.**
  *Chosen: a public `cdb_conn_durability` mirror* mapped explicitly in the facade,
  so the public API does not depend on an internal header's enum.

## Consequences

- External consumers get a small, stable, opaque surface to pin: open/close,
  transactions, and a dual-form version — enough to embed and bracket work, with
  CMBQL / iteration arriving in F1 behind the same opacity.
- The facade is a new heap-backed translation unit compiled into the `combolite`
  library; the embeddable no-heap core and siblings' direct-`src/` path are
  unchanged. The facade's heap use is confined to this layer (ADR-0002/0011/0016).
- The internal engine-config and handle layouts stay free to evolve without an ABI
  break, at the cost of a small mapping layer in the facade.
- Two committed gates (opaque-boundary, no-engine-logic) now guard the boundary;
  they must stay green like any other gate. The symbol-versioning *mechanism*
  (linker version scripts) and the compile/link-skew *enforcement* beyond the
  runtime query are deferred to a later slice (F2).
