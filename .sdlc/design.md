I have enough to design. The deliverable is a single hermetic Unity test file plus one `cdb_add_test` line — a brownfield test-coverage increment, no `src/` behavior change. Here's the architecture.

---

# Design — `cdb_link.c` coverage ratchet (ref #18)

## 1. Context & constraints

Brownfield, test-only increment on `combolite-core`. Raise C line coverage of `src/cdb_link.c` toward 100% by adding targeted Unity tests for its remaining error/edge/branch paths. Hard constraints from the spec:

- **Zero `src/` behavior change** unless a genuine testability/UB seam is unavoidable (→ call out; default **defer**).
- **One NEW test file** `tests/test_cdb_link_ratchet.c`, registered by **exactly one** added `cdb_add_test(...)` line; no other `tests/CMakeLists.txt` change.
- Hermetic, existing-style, in-memory faultenv fixtures; initialize every local at declaration; guard every pointer before deref; NULL/negative paths pass the bad value then **ASSERT the returned `cdb_status`**.

The existing `tests/test_link_live_filter_f40.c` is the canonical harness template (faultenv arena → `cdb_db_open` → doc store → `cdb_link_define_type` → `begin/commit` → `cdb_doc_insert` for live ends). All target paths except two CORRUPT branches are reachable through the public API as-is (verified against `test_link.c`).

## 2. Components

Single compilation unit — the new test executable `test_cdb_link_ratchet` — composed of:

| Component | Responsibility |
|---|---|
| **Fixture harness** (`setUp`/`tearDown`, static arenas, `open_db`, `begin`/`commit`, `new_doc`, `D(entry)`) | Build a fresh in-memory `cdb_db` on a `cdb_faultenv` arena per test; no shared mutable state across tests. Mirrors the f40 template. |
| **SUT driver helpers** (`define(...)`, `live_count(...)`, small assert wrappers) | Thin, intent-revealing wrappers over the `cdb_link_*` public API to keep each test readable (arrange-act-assert). |
| **Test cases** (one `test_*` per AC) | Each drives one guard/error/edge cluster and asserts the typed `cdb_status`. |
| **`main`** | `UNITY_BEGIN` → `RUN_TEST(...)` each case → `UNITY_END`. |

## 3. Interfaces (SUT surface exercised) → AC / real site map

All site names below are the **actual** functions in `src/cdb_link.c` (confirmed); AC sub-line sites are already consistent, no rename needed.

| Test case (AC) | Public entry → internal site(s) | Asserted outcome |
|---|---|---|
| `test_define_type_invalid_args` (AC4) | `cdb_link_define_type` → `link_define_type_in` | bad cardinality / `on_delete` / `enforced` / NULL name / `len==0` / `len>CDB_CATALOG_NAME_MAX` → `CDB_E_INVALID_ARG` each |
| `test_scan_null_guards` (AC5) | `cdb_link_scan` | NULL `db`, NULL `n`, (`out==NULL && max>0`) → `CDB_E_INVALID_ARG` each |
| `test_list_bad_direction` (AC6) | `cdb_link_list` → `link_list_in` | out-of-range `direction` → `CDB_E_INVALID_ARG` |
| `test_nan_weight_rejected` (AC7) | `cdb_link_add`→`link_add_in`, `cdb_link_reinforce`→`link_reinforce_in` | NaN weight → `CDB_E_INVALID_ARG` |
| `test_add_exists_and_dead_end` (AC8) | `link_add_in` | live pair → `CDB_E_EXISTS`; dead source/target → `CDB_E_NOT_FOUND` |
| `test_reinforce_remove_not_live` (AC9) | `link_reinforce_in`, `link_remove_in` | non-live pair → `CDB_E_NOT_FOUND` |
| `test_enforced_cardinality_refuse` (AC10) | `link_add_in` → `any_live` | 1:1 and 1:N second live source/target → `CDB_E_STATE` |
| `test_tx_ready_state_errors` (AC11) | `tx_ready` | mutate with no open tx and with failed tx → `CDB_E_STATE` |
| `test_empty_store_short_circuit` (AC12) | `open_store`, `cdb_link_check_delete`, `link_scan_in`, `link_list_in` | no link store → `CDB_OK`, empty results |
| `test_apply_skip_and_revive` (AC13) | `cdb_link_apply` | unparseable / create-on-live / create-for-good-gone / reinforce-or-unlink-of-non-live → `CDB_OK` no-op; create-of-removed revives, `removed` incremented |
| `test_on_delete_drop_cascade` (AC14) | `ends_gone`, `cdb_link_on_delete`, `cdb_link_on_drop` | delete tombstones (gone flag); drop tombstones store-wide; cascade type erases |

Unexercised-by-design (deferred, see ADR-2): `row_get` `vlen != VAL_LEN → CDB_E_CORRUPT`, `scan_at` `CDB_E_BUFFER_TOO_SMALL → CDB_E_CORRUPT` — not reachable through the public API without a src seam.

## 4. Data flows

```
static byte arenas ─▶ cdb_faultenv_init ─▶ cdb_env
cfg (pager/catalog/doc/idx staging) ─▶ cdb_db_open ─▶ cdb_db
  cdb_db_create_store(DOCUMENT)        ─▶ pool (live-end source)
  cdb_link_define_type                 ─▶ catalog link type + $links store
  cdb_tx_begin ─▶ cdb_doc_insert/cdb_link_* ─▶ journal records ─▶ cdb_tx_commit
                                                                  └▶ cdb_link_apply (rows)
  test ◀── cdb_status / cdb_link out-rows ──  ASSERT typed status + field values
```

Everything is in-process, in-memory, synthetic. No clock/network/filesystem; `tearDown` is a no-op because every arena is re-initialized in `setUp` (hermetic, order-independent — AC15).

## 5. Trust boundaries (STRIDE)

Test-only change → **no new production trust boundary** is introduced. The one meaningful boundary is the SUT's own, re-affirmed by these tests:

| Element | STRIDE | Note (what the tests prove) |
|---|---|---|
| Untrusted inputs → `cdb_link_*` public API (NULL/negative/NaN/oversize/out-of-range) | **T** (Tampering), **D** (DoS via malformed input) | Fail-closed: each returns a *typed* error, never proceeds/UB/garbage (AC4–AC11). This is the deliverable, per `std-cwe` CWE-20/-476/-690. |
| Journal payload → `cdb_link_apply` (unparseable / stale) | **T**, **I** (Information/integrity) | Apply is logically-infallible: skips nonsensical records as `CDB_OK` no-op, no state corruption (AC13). |
| Entry lifecycle → `on_delete`/`on_drop`/`ends_gone` | **I**, **E** (end-gone ⇒ no silent live-read) | Tombstone/cascade semantics hold; dead ends never surface as live (AC14). |
| Test fixtures / arenas | — | Internal, synthetic, non-sensitive (spec §6). No secrets, no prod data. |

**Threat-model/design-review trigger:** only if FR9's src seam is exercised. Per ADR-2 the seam is **deferred**, so there is nothing to escalate — flagged here for the gate record.

## 6. Key ADR decisions

- **ADR-1 — One indivisible test module.** The deliverable is a single `.c` file plus a coupled one-line CMake registration. The file cannot be split across engineers without violating parallel-edit atomicity (master §1), and the spec mandates exactly one new file + one `cdb_add_test` line. → **one engineer slice.** Consequence: no cross-file coordination; the module is self-contained.
- **ADR-2 — Public-API-only; no `src/` seam; defer genuinely-unreachable lines.** The spec allows a testability/UB seam only if unavoidable and called-out. The two `CDB_E_CORRUPT` branches (`row_get` vlen, `scan_at` buffer) need a fault seam that would add production surface for a persistence path. Per the spec's stated default (ratchet-up, not absolute 100%) and fail-closed bias, **leave those lines uncovered rather than widen src attack surface.** AC1's oracle is the ratchet floor (delta ≥ 0 vs baseline, > 0 vs pre-change), which this satisfies. Any later coverage of those lines is a separate #18 child issue.
- **ADR-3 — Per-test hermetic fixtures.** `setUp` rebuilds the faultenv arena + `cdb_db` every test; `tearDown` closes/no-ops. Guarantees isolation, order-independence, and a reproducible ratchet number (AC15) — avoids stateful flake on the enforced-cardinality and apply-revive setups.
- **ADR-4 — Drive engine hooks through the public header.** `cdb_link_apply` / `cdb_link_on_delete` / `cdb_link_on_drop` / `cdb_link_check_delete` are declared public in `cdb_link.h`; exercise them directly for the apply-skip/revive and cascade cases where a crafted `cdb_delta` or direct call is cleaner, and via normal `cdb_doc_delete` / `cdb_db_drop_store` / commit flows otherwise. No access to statics required.
- **ADR-5 — Gate-friendly C idioms.** Every local initialized at declaration; every pointer guarded before deref; NULL/invalid passed then status asserted; explicit negative/abuse cases are first-class (AC17, `lang-cpp`). Keeps the sanitizer/analyzer/format gates green with no new findings.

## 7. Risks

- **`tx_ready` failed-tx branch (AC11):** forcing `db->failed` inside a tx may need a deliberate in-tx error (e.g. an operation that fails) rather than a direct field poke. Engineer resolves against `test_link.c` patterns; if not cleanly reachable via public API, cover the `!in_tx` half (already a `CDB_E_STATE` site) and note the residue — still a ratchet gain, no src change.
- **Ratchet baseline granularity (spec Assumption):** AC1 assumes the #18 gate records a per-file/includes-`cdb_link.c` baseline. Confirm granularity before finalizing; does not change the design (more covered lines is monotonically good either way).

---

## Module manifest

```json
{"modules": [
  {"name": "link_ratchet_tests", "paths": ["tests/test_cdb_link_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity test file raising cdb_link.c line coverage toward 100% (AC4-AC17): invalid-arg/guard paths (link_define_type_in, cdb_link_scan, link_list_in), NaN/exists/dead-end/not-live/enforced-cardinality errors (link_add_in, link_reinforce_in, link_remove_in, any_live), tx_ready state errors, empty-store short-circuits (open_store, cdb_link_check_delete, link_scan_in), apply skip/revive (cdb_link_apply), and on_delete/on_drop/cascade tombstoning (ends_gone, cdb_link_on_delete, cdb_link_on_drop); plus the single coupled cdb_add_test(test_cdb_link_ratchet) registration line. Public-API-only, no src/ change (ADR-2); per-test hermetic faultenv fixtures (ADR-3). Site names consistent with real cdb_link.c functions.", "depends_on": []}
]}
```

**Decomposition note:** genuinely one module — the test file is a single indivisible unit (same-file atomicity, master §1) and the `cdb_add_test` line is coupled to it; splitting would violate the parallel-edit mandate and the spec's one-file constraint (ADR-1). The CMake path is listed in this module because the single registration line must be edited atomically with the file it registers; no peer module touches `tests/CMakeLists.txt`.

## Status

- **Build/test:** design only — no files written, no gates run (implementation phase builds the module slice).
- **Gate requests awaiting human approval:** none. No commit/push/PR/deploy/secret/outward action taken. No `src/` behavior change proposed (ADR-2 defers the seam), so no threat-model escalation.
- **Further-delegation needs:** none — single engineer slice suffices.