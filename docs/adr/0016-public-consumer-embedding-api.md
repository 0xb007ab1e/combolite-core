# 16. Public consumer embedding/query API — a versioned C ABI facade over the core/CMBQL engine

Date: 2026-12-14

## Status

Proposed — **surfaced for human review** (this revisits Accepted [ADR-0012](0012-dual-build-core-and-direct-consumption.md); a human reviewer signs off before any implementation slice lands).

**Amends / partially-supersedes [ADR-0012](0012-dual-build-core-and-direct-consumption.md) for the external-embedding case only.** ADR-0012's choice — "no public facade; in-umbrella siblings include `src/` directly" — stands unchanged for in-tree siblings (`combolite-serve`). This ADR adds a scoped public surface for *external, out-of-umbrella* consumers, exactly the case ADR-0012 reserved for later ("If an *external*, out-of-umbrella embedder ever appears, a clean public API … can be revisited then"). ADR-0012's own record is **not rewritten** (append-only); this ADR is the revisiting it invited. It re-introduces a facade in the spirit of the superseded [ADR-0011](0011-opaque-public-facade.md), but **scoped to external consumers**, not replacing the white-box core for siblings.

This is a **design-only** ADR (like ADR-0013/0014): it decides the contract and sequences the implementation. No product code, no header implementation, no engine change lands with this record. Implementation lands later as slices F0..F3.

## Context

combolite-core's stated goal is "an embeddable datastore for agentic AI." The core/CMBQL engine is complete: M21 (CMBQL structured core), M22 (CMBQL text language), M23 (cross-store transactions), M24. Yet **no stable, versioned PUBLIC API lets an external application open a database, run CMBQL, and read results.**

The public headers under `include/combolite/` cover `cdb_blob` / `cdb_common` / `cdb_crdt` / `cdb_crypto` / `cdb_env` / `cdb_storage` / `cdb_value` — the data-model and environment primitives. There is **no public `cdb_db.h`**, no public open/close, no public transaction entry, no public CMBQL-submit entry. The session/query API lives in `src/cdb_db.h` (≈900 lines, the full `struct cdb_db`, ~50 functions, 9 internal `#include`s) — a deliberately white-box, caller-owned-buffer contract for embedded callers (ADR-0002, ADR-0011 Context).

Per **ADR-0012 (Accepted)**, the only supported embedding path is **in-tree**: `combolite-serve` includes `src/cdb_db.h` directly and links `libcombolite`. ADR-0012's reasoning — white-box zero-overhead access, acceptable coupling *because consumers are in the same `db-combolite` umbrella* — is sound **for siblings**. It explicitly deferred the external case.

That external case has now arrived. Concrete consumers exist outside the umbrella:

- **Larder** — an external Rust application embedding combolite-core as its datastore.
- **JEV's memory layer** — consuming the engine as a library.

An out-of-umbrella consumer that follows ADR-0012's "include `src/` directly" path must:

- reach into `src/` internals (unstable: `struct cdb_db` layout, the 9 internal headers, ~50 white-box functions);
- size and own every pager/scratch buffer itself (the white-box contract);
- track `src/`-header changes that break on **every internal refactor** — there is **no ABI guarantee, no versioning, no opaque boundary**.

This **defeats "embeddable" for anyone outside this repo.** ADR-0012's "acceptable coupling in-umbrella" does not hold out-of-umbrella: there is no shared build, no shared release cadence, no shared refactor coordination. White-box, zero-overhead, re-buildable-in-lockstep — the three premises of ADR-0012's no-facade stance — are precisely the premises that external consumers lack.

**`combolite-serve`'s own public surface does not close this gap.** Serve exposes the KV/doc `cdbs_abi` (serve#5 B0a/B0b + its Python binding) plus SV1/SV2. That surface is **KV/doc only — it does not expose CMBQL**, and it is the **serve lane** (a server-class, async serving boundary), **not a core embedding API**. An external app that wants to embed the core *and run CMBQL* has nowhere to bind.

So the forces are:

1. The "embeddable" product promise requires a stable surface external apps can pin.
2. ADR-0012 (Accepted) says no facade — but its rationale is scoped to in-umbrella siblings.
3. The engine (M21–M24) is complete and must **not** be duplicated or forked by a new surface (tenet 1 — reuse the verified engine).
4. A public API is a **trust boundary** facing untrusted external callers and must be threat-modeled (STRIDE) and fail-closed.

## Decision

Introduce a **public, versioned consumer C ABI facade** over the **existing** core/CMBQL engine, as **additive** public API, **while keeping direct-`src/` consumption for in-tree siblings** (`combolite-serve`) where ADR-0012's white-box/zero-overhead reasons still hold.

The facade is the **single versioned contract external consumers pin** instead of `src/` internals. It wraps the engine; it adds **no new engine logic.**

### What the facade is

- **A thin wrapper over M21–M24, zero new engine logic.** It calls the existing `cdb_db_open`/`cdb_db_close`, `cdb_tx_begin`/`cdb_tx_commit`/`cdb_tx_abort`, the CMBQL compiler (`cdb_compile_query` / the `cdb_db_query` text path), and `cdb_exec_*` row iteration. It owns only the *heap allocation of the handle and scratch buffers* and the *opaque boundary* — it must **not** duplicate, fork, or re-implement any engine behavior (project tenet 1: reuse the verified engine). Verified behavior stays in one place.
- **An opaque handle — no internal structs cross the ABI.** The public header declares an opaque, incomplete connection type (recommended name **`cdb_conn`**, to avoid colliding with the internal `struct cdb_db`; see "Surface shape" naming note). The full `struct cdb_db`, the 9 internal headers, `cdb_db_config`, and `cdb_pager_config` stay private in `src/`. No internal pointer, struct layout, or buffer-sizing contract is exposed. (This is the ADR-0011 opaque-typedef discipline, scoped to the external surface.)
- **Semantic-versioned ABI.** A `CDB_ABI_VERSION` macro encodes **major.minor.patch** at compile time, plus a **runtime version query** (`cdb_abi_version()` returning the linked library's version) so a consumer can detect compile-vs-link skew. The facade is the versioned contract external consumers pin (the strict-typed-boundary mandate, `std-supplychain`). **Evolution is additive-only within a major**: new functions/enum values/option fields may be added within a major; existing symbols, signatures, struct sizes, and enum values are frozen. A breaking change requires a **major** bump.
- **Fail-closed, boundary-validated.** Every entry validates its arguments as untrusted and returns a `cdb_status` on error, never a partial handle or UB — see STRIDE below.

### What the facade is NOT

- Not a replacement for the white-box `src/` core: embedded (no-heap) callers and in-umbrella siblings keep using `src/cdb_db.h` directly, unchanged (ADR-0012 for siblings; ADR-0002 for no-heap embedders).
- Not new CMBQL/engine semantics, not a new on-disk or wire format, not a new query dialect — it submits the *existing* CMBQL to the *existing* compiler/executor.
- Not the serve lane: it does not subsume or compete with serve's `cdbs_abi` (see "Relationship to serve's `cdbs_abi`").

### Surface shape (contract, not implementation)

Public header(s) under `include/combolite/` — names as **shape**, bodies deferred to F0+:

- **`include/combolite/cdb_db.h`** — the embedding surface. It includes only *public* headers (`cdb_common.h` for `cdb_status`, `cdb_value.h`, `cdb_env.h`), never an internal one.
  - **Env / config:** a small public open-options struct (path/base, create flags, page size, cache sizing, optional env override, enclave/key reference) exposing **no internal type**; zero-initialized fields take safe defaults. The facade computes white-box buffer sizes internally from these options (via the existing `*_size()` helpers) — the caller never sizes a buffer.
  - **Open / close:** `cdb_db_open(path, options, cdb_conn **out)` heap-allocates the handle + every scratch/pager buffer, fills the private `cdb_db_config`, calls the white-box `cdb_db_open`, and returns the opaque `cdb_conn *`. `cdb_db_close(cdb_conn *)` tears down and frees everything deterministically (`topic-resource-management`), never leaving a partial handle.
  - **Transactions:** `begin` / `commit` / `abort` over the opaque handle, wrapping `cdb_tx_begin(durability)` / `cdb_tx_commit` / `cdb_tx_abort`. (Savepoint/rollback may be added additively later.)
  - **CMBQL submit — both forms:**
    - **Text form (M22):** submit CMBQL source text **with bound parameters** (wrapping `cdb_db_query` / `cdb_compile_query` + `cdb_eval_param`). Parameters are passed as typed values, never string-interpolated (injection-safe; see STRIDE Tampering).
    - **Compiled structured form (M21):** submit the pre-compiled wire form for programmatic, injection-safe, hot-path use (wrapping `cdb_compile_query` → `cdb_exec_open`). This is the recommended path for machine-generated queries.
  - **`cdb_status`** is the sole error surface (already public in `cdb_common.h`); the facade maps only public status codes outward and **never** leaks an internal reason, pointer, or offset.
- **`include/combolite/cdb_exec.h`** — result iteration. Exposes **row/result iteration reusing `cdb_exec_row`** (and the field-accessor shape `cdb_exec_row_get_field`), over an opaque cursor handle. The internal `struct cdb_exec_cursor`, arenas, vtables, and ops stay private; the public surface is open-cursor / next-row / get-field / close-cursor plus a bounded result contract.

> **Naming note (resolved design point).** The spec names the header `include/combolite/cdb_db.h`, which shares a *basename* with internal `src/cdb_db.h`. These are distinct files in distinct directories, but to avoid a type clash the public **opaque type is named distinctly (`cdb_conn`)** rather than reusing `cdb_db` — because the facade's own `.c` must include the internal `src/cdb_db.h` (the full `struct cdb_db`) in the same translation unit, so the public header cannot also typedef `cdb_db` as an incomplete type there. Keeping the public handle `cdb_conn` removes the collision cleanly. The exact spelling is confirmed at F0; the *principle* (distinct public opaque type, no basename/type clash) is decided here.

### Semver / ABI-stability expectations

- `CDB_ABI_VERSION` (compile-time macro) + `cdb_abi_version()` (runtime query) are the pinned contract. Initial value and the symbol-versioning mechanism (linker version scripts vs macro-only + a symbol-inventory test) are an **F2 design point**, flagged here, not fixed.
- Within a major: additive-only — add symbols/fields/enum values; never remove or re-signature an existing one, never reorder or resize a public struct, never renumber a `cdb_status`. The F2 ABI-stability test is the deterministic gate that enforces this (a symbol/version/size inventory, diffed per release).
- Consumers compile against a pinned header version and link a compatible library major; a runtime mismatch is detectable via `cdb_abi_version()` and fails closed.

### Relationship to serve's `cdbs_abi`

Two **distinct lanes**, deliberately:

- **Serve lane — `cdbs_abi` (combolite-serve).** The KV/doc + (future) async serving surface: a server-class boundary with its own worker-pool/async-I/O model (ADR-0010) and its Python binding (serve#5). KV/doc today; **no CMBQL**.
- **Core lane — this facade (`cdb_db.h` + `cdb_exec.h`).** The direct-embed + **CMBQL** surface: an external app links the core library in-process and runs CMBQL against an opaque connection. No server, no network, no worker pool.

They are complementary, not redundant: an app that wants an in-process embedded datastore with CMBQL uses the **core facade**; an app that wants a served/remote KV/doc endpoint uses **serve's `cdbs_abi`**. **Long-term, serve *could* consume this core facade instead of `src/` directly** — collapsing serve's core coupling onto the same stable opaque boundary. That serve-refactor is **noted, not decided here** (it trades serve's current white-box zero-overhead access, which ADR-0012 deliberately keeps, for stability — a separate decision when/if serve wants it).

### Enforcement (JEV gates)

This ADR adds no code, so it adds no new product gate here; it **specifies** the gates the implementation slices must ship (each dogfooded in per `topic-deterministic-gates`):

- **Opaque-boundary gate (F0):** the public headers `#include` only public headers — never an internal `src/` header; no internal struct/type name appears in a public header. Deterministic grep/AST check, fail-closed.
- **No-new-engine-logic gate (F1):** the facade `.c` contains no query/exec/compile *logic*, only pass-through calls into existing engine entry points (reviewed; a symbol-reference check that the facade calls `cdb_db_*`/`cdb_tx_*`/`cdb_compile_*`/`cdb_exec_*` and defines no parallel engine path).
- **ABI-stability gate (F2):** a symbol/version/struct-size inventory; a diff that removes/renumbers/resizes a public symbol without a major bump **fails** (chaos-validated with a deliberate breaking change that must go red).
- **Injection-safety + DoS-bound tests (F1):** adversarial/fuzz tests that untrusted CMBQL text with parameter values never produces a string-built query crossing the compiler, and that result size / query complexity are bounded (`topic-testing` adversarial battery). The embeddable-profile no-heap gate (ADR-0012 gate 4) is unaffected: the facade is a heap-capable, external-only surface built as additive API, not part of the no-heap core.

### Slice plan (design-only; sequenced, land later)

- **F0 — facade skeleton.** `include/combolite/cdb_db.h` skeleton: env/config options, `cdb_db_open`/`cdb_db_close`, transaction begin/commit, `cdb_status` surface, `CDB_ABI_VERSION` macro + `cdb_abi_version()` runtime query, opaque `cdb_conn` handle. A round-trip open → begin → commit → close test; opaque-boundary gate; ASan-clean teardown. **No CMBQL yet.**
- **F1 — CMBQL submit + iteration.** CMBQL submit (text form M22 **and** compiled structured form M21) + row/result iteration reusing `cdb_exec_row`, over the opaque cursor. Parameterized / injection-safe (no string-built queries crossing); result-size bound at the boundary. Injection-safety + DoS-bound adversarial tests.
- **F2 — ABI stability + versioning + docs + supply-chain.** Symbol/version contract tests (the ABI-stability gate), the public API reference + examples (`topic-documentation`), and the pinned, versioned surface as a supply-chain artifact (`std-supplychain`). Decides the initial `CDB_ABI_VERSION` value + symbol-versioning mechanism.
- **F3 — reference language binding.** One reference binding over the C ABI proving an external app embeds via the stable surface — targeting the **Larder Rust consumer**'s needs (a cffi/ctypes Python binding can reuse serve#5's pattern). Names the target; defers binding impl specifics.

## Alternatives

**(a) Keep ADR-0012's no-facade stance; wait for combolite-serve to mature into the external surface. — Rejected.**
Serve's `cdbs_abi` is **KV/doc only and does not expose CMBQL**, and it is the **serve lane** (server-class, async), not a **core embedding** API. External apps that want in-process embedding with CMBQL are **blocked now** — Larder and JEV's memory layer exist today. Waiting leaves them coupled to `src/` internals (unstable, unversioned, breaks on every refactor). ADR-0012's "revisit when an external embedder appears" condition is **met**; this is that revisit.

**(b) A full opaque facade replacing direct-`src/` consumption for everyone, including in-tree siblings. — Rejected.**
ADR-0012 deliberately keeps **direct-`src/`, white-box, zero-overhead** access for in-umbrella siblings (`combolite-serve`): they share the build, release cadence, and refactor coordination, so the coupling is acceptable and the zero-overhead white-box path serves the Speed tenet. Forcing siblings through a facade would **regress** that performance and re-litigate a decision whose premises still hold for them. The gap is specifically the *external* case; the fix should be scoped to it.

**(c) A scoped external-consumer facade (additive public ABI) + keep direct-`src/` for in-tree siblings. — CHOSEN.**
Resolves the exact gap (external consumers get a stable, versioned, opaque surface) **without** regressing siblings (who keep ADR-0012's white-box path). It is additive (the core and the sibling path are untouched), it reuses the verified engine with no new logic (tenet 1), and it re-introduces the ADR-0011 opaque-facade discipline **scoped to where its cost is justified** — the external boundary that actually needs ABI stability. Minimal, surgical amendment of ADR-0012, not a reversal.

**(d) Language bindings only (Rust/Python) over `src/`, with no C ABI facade. — Rejected.**
A stable C ABI is the **lingua franca** every binding wraps; bindings are generated/maintained against it. Bindings written directly over `src/` internals are **just as unstable** as any other `src/` consumer — every binding would break on every internal refactor, and each language would re-derive the opaque boundary independently. The correct layering is **one versioned C ABI**, then thin bindings over it (F3). This option skips the load-bearing layer.

## Consequences

**Positive.**
- External consumers (Larder, JEV memory layer, future third parties) get a **specified, versioned C ABI contract to pin** instead of `src/` internals; internal refactors stop breaking them. "Embeddable datastore" becomes true for out-of-umbrella consumers.
- The engine is reused, not forked (tenet 1): one verified code path for compile/exec/txn; the facade is pass-through.
- In-tree siblings are **unaffected** — ADR-0012's white-box direct-`src/` path stands; no Speed regression for serve.
- Future core refactors stay free behind the opaque boundary; only the (small, additive-only) public surface is a compatibility commitment.

**Negative / trade-offs.**
- A new public surface to maintain, document, and hold stable under semver — but far smaller and more stable than the ~50-function white-box `src/cdb_db.h`, and the F2 gate enforces stability mechanically.
- Amending an Accepted ADR (0012) is contentious; mitigated by strict scoping to external consumers (option c) and **human sign-off** before implementation.
- A heap-capable external surface sits alongside the no-heap core — but as **additive external-only** API, it does not touch the embeddable-profile no-heap guarantee (ADR-0012 gate 4 unaffected).

**Security — STRIDE (the public C ABI is a trust boundary facing untrusted external callers).**
Every facade entry point validates its inputs as untrusted and **fails closed** (returns a `cdb_status`, never a partial handle, UB, or silent proceed) — master §2.

- **S — Spoofing / T — Tampering (Injection).** CMBQL submitted from untrusted input is **parameterized**: values are bound as typed `cdb_eval_param`s, never string-interpolated into query text, so **no string-built query crosses the ABI** into the compiler (`std-cwe` CWE-89-class, `std-owasp-proactive` #5). The compiled structured form (M21) is the injection-safe programmatic path. The compiler rejects malformed/injected input with a `cdb_status`, not a crash. F1 ships adversarial/fuzz tests proving this.
- **R — Repudiation.** The facade is a pass-through to the engine's existing writer/audit chain (ADR-0005 governance events, enclave attribution) — it neither bypasses nor weakens audit; the writer principal is the engine's, carried through unchanged.
- **I — Information disclosure.** **Opaque handle**: no internal pointer, struct layout, buffer address, or offset crosses the ABI (public headers include no internal header; the handle is incomplete-type `cdb_conn`). **`cdb_status` never leaks internals** — only public status codes map outward; internal reasons, offsets, and paths stay server-side/log-side (`std-cwe` CWE-200, `topic-error-handling` safe disclosure). Compile errors surface a bounded, sanitized diagnostic, not raw internal state.
- **D — Denial of service.** The boundary **bounds query complexity and result size**: caps on result rows/bytes and on query/compile complexity, enforced at the facade before unbounded work (`std-owasp-api` API4-analog, `topic-testing` resource-exhaustion). Bounded, caller-owned iteration (next-row) rather than materializing unbounded results. Default bound values are an **F1 design point** (the ADR states the requirement to bound, not the numbers).
- **E — Elevation of privilege.** The facade **enforces the same access/crypto/enclave controls the engine does, and never bypasses them**: enclave open (`cdb_db_open_enclave`), key provider, and permission checks (`cdb_db_check_perm`) run through the engine's existing paths — the facade cannot open an enclave store or read encrypted pages without the engine's own authorization and key material. It is a wrapper, not a side door. Least privilege: the opaque surface exposes only the operations external consumers need, nothing that reaches past the engine's own checks.

**ABI integrity / supply chain.** The versioned surface is the **pinned contract** external consumers depend on (`std-supplychain`): semver discipline, symbol/version stability (F2 gate), additive-only within a major. A consumer cannot be **silently** broken — a breaking change forces a major bump, and a runtime version mismatch is detectable via `cdb_abi_version()` and fails closed.

**Follow-ups.**
- Implementation lands as **F0..F3** (above); each slice is dogfooded through the JEV gate with its own chaos-validation.
- **Open:** initial `CDB_ABI_VERSION` value + symbol-versioning mechanism (F2); result-size / query-complexity bound defaults (F1); whether serve's `cdbs_abi` eventually consumes this facade instead of `src/` (noted, deferred — a serve-lane decision).
- **Assumption to verify at F0:** M21–M24 expose internal `cdb_db`/`cdb_exec`/`cdb_compile_*` seams the facade can wrap with no new engine logic, and `cdb_exec_row` is reusable across the opaque boundary. If a seam is missing, that is new engine work outside "thin facade" and must be flagged — not absorbed silently.

## References

- Amends/partially-supersedes [ADR-0012](0012-dual-build-core-and-direct-consumption.md) (external-embedding case) · spirit of [ADR-0011](0011-opaque-public-facade.md) (opaque facade, scoped to external consumers) · [ADR-0002](0002-no-heap-caller-owned-memory-model.md) (white-box no-heap core, kept for embedders/siblings) · [ADR-0010](0010-async-multithreaded-serving-layer.md) (serve lane).
- Engine wrapped: M21 (CMBQL structured core), M22 (CMBQL text), M23 (cross-store txns), M24 — internal `src/cdb_db.h`, `src/cdb_exec.h`, `src/cdb_compiler.h`; public `include/combolite/cdb_common.h` (`cdb_status`).
- `workflow-threat-model` (STRIDE) · `std-owasp-proactive` #5 + `std-cwe` (injection, info-disclosure, DoS) · `std-supplychain` (pinned versioned surface) · `topic-api-design` (stable contract, opaque handle, versioning) · `topic-resource-management` (deterministic teardown) · `topic-deterministic-gates` (per-slice gates) · `topic-testing` (adversarial/fuzz). Serve: `cdbs_abi` (serve#5 B0a/B0b, SV1/SV2).
