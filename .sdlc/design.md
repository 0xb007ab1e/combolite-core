# Design — `cdb_vec.c` Coverage Ratchet (combolite-core #18)

## 1. Nature of the change
Brownfield, test-only increment. **One new hermetic Unity test file** + **one `cdb_add_test` registration line**. Default **zero `src/` diff** (AC10 fail-closed: any src hunk requires an explicit "testability/UB seam" justification in the commit body, else the diff must be empty). Goal: strictly-positive per-file C line-coverage delta on `src/cdb_vec.c`, repo coverage gate stays green (AC1/AC2), advancing the §4 waiver toward retirement of #18.

This is genuinely a **single-file deliverable**: the whole test file is one atomic unit (parallel-edit atomicity — no module may split a `.c` file with another), and its CMake registration is one line in the shared `tests/CMakeLists.txt`. Decomposition is therefore one module; an artificial split would create non-disjoint paths (same file) or a meaningless, non-independently-buildable 1-line slice. Honest decomposition over theater.

## 2. Components & interfaces
**New test file** `tests/test_cdb_vec_ratchet.c`, structured as:

| Component | Interface (consumed) | Responsibility |
|---|---|---|
| Harness/fixtures (`setUp`/`tearDown`/`open_db`/`make_coll`/`make_vec`) | `cdb_faultenv`, `cdb_db_*`, `cdb_vec_*` public API (mirrors `test_vec_cov.c`) | In-memory faultenv arena + pager; build/fill collections; craft encoded vectors; craft corrupt settings |
| `test_cdb_vec_ratchet_decode_corrupt` (AC5) | `cdb_vec_create`/`_describe`, catalog store-record mutation | Drive `decode_settings`/`get_int`/`get_text`/`measure_fits`/`vector_bytes` default → `CDB_E_CORRUPT`/0 |
| `test_cdb_vec_ratchet_open_create_reject` (AC6) | `cdb_vec_create`/open path (`coll_get`,`vec_create_in`,`vec_describe_in`) | Arg/state/not-found/unsupported/corrupt/exists/overflow rejections, each asserted on returned status |
| `test_cdb_vec_ratchet_elem_measure_edges` (AC7) | insert/search/`cdb_vec_get` driving `half_to_float`,`distance`,`vector_of`,`popcount8` | Subnormal/inf/NaN half-floats; four measures incl. zero-vector→1.0; `vector_of` shape/NaN/inf rejection |
| `test_cdb_vec_ratchet_block_graph_edges` (AC8) | graph lifecycle + crafted corruption via index/catalog records | `block_read` guards, `rec_offer` dedup/order/drop, `rec_remove`, `meta_live` underflow, `ep_next`/`ep_get` bad-kind → `CDB_E_CORRUPT` |
| `test_cdb_vec_ratchet_abuse_paths` (AC9) | NULL/invalid inputs to public `cdb_vec_*` | NULL-then-assert-status; no assert reads through an unguarded pointer |

`main()` registers all five via `RUN_TEST`. **Function names are the behavioral-gate named sites — kept verbatim from the ideation `sites:` lines so AC5–AC9 traceability resolves.**

**Registration:** one line `cdb_add_test(test_cdb_vec_ratchet)` appended under the #18 ratchet section of `tests/CMakeLists.txt`; nothing else (AC4). ctest name = that identifier; Unity function names = the sites.

## 3. Data flows
```
faultenv arena (in-mem bytes)  ──cdb_db_open──▶ pager ──catalog/index──▶ coll settings record (field 16)
   │                                                                          │
   │  craft corrupt bytes / crafted vector encodings (untrusted input)        │ decode_settings / block_read / rec_get
   ▼                                                                          ▼
 test fixture ──public cdb_vec_* call──▶ parser/validator ──returns──▶ cdb_status  ──TEST_ASSERT──▶ verdict
```
All ephemeral, deterministic, repeatable; no network/FS/wall-clock; fixed RNG seeds per test (AC3).

## 4. Trust boundaries (STRIDE)
One boundary is **surfaced, not newly introduced**: `decode_settings` / `block_read` / `rec_get` / `vector_of` parse **persisted, attacker-influenceable bytes** (on-disk settings, block pages, graph records, caller vector encodings) → an untrusted-input→parser boundary.

| STRIDE | Concern at this boundary | This increment's role |
|---|---|---|
| **T**ampering | corrupt settings/block/record bytes | Tests assert parsers **reject** (`CDB_E_CORRUPT`) rather than deref/UB — the adversarial proof (master §4, CWE-20/CWE-476) |
| **I**nfo disclosure / **E**oP | malformed vector (NaN/inf, wrong shape, non-canonical) | `vector_of` → `CDB_E_INVALID_ARG` asserted |
| **D**oS | out-of-range dims/k, overflow (one vector won't fit) | `CDB_E_OVERFLOW`/`CDB_E_CORRUPT` asserted |
| **S**/**R** | n/a (no identity/audit surface added) | — |

No code is granted new privilege; no new boundary, endpoint, or dependency. Data classification: synthetic fixtures only → public/internal; no PII/PHI/production data (master §5 satisfied by construction).

## 5. Reachability strategy (AC10 guard)
Static/internal targets (`decode_settings`, `rec_offer`, `half_to_float`, `ep_next`, …) are exercised **only through public entry points** (`cdb_vec_create`/`_open`/`_describe`/`insert`/`search`/`create_graph`/`refresh`) and through **crafted persisted bytes** (corrupt a store's settings record / graph index value, then reopen). A line reachable only via real I/O-fault injection or with no public path is **listed as open residue — never forced with an unjustified `src/` seam**. If a seam becomes unavoidable it is behavior-preserving and documented (AC10); default and expectation: empty `src/` diff.

## 6. Key ADRs
- **ADR-001 — Test-only, zero-src-diff by default.** Satisfies #18 ratchet + §4 without behavior risk; src edits gated by AC10 justification. *Consequence:* some unreachable lines remain open residue, acceptable for an incremental step.
- **ADR-002 — Reuse `test_vec_cov.c` harness pattern.** In-memory faultenv/pager for hermeticity + determinism (AC3); no new fixtures infrastructure.
- **ADR-003 — Reach internals via public API + crafted corrupt bytes, not seams.** Keeps the parser trust-boundary proofs honest; preserves AC10.
- **ADR-004 — Gate hygiene as a construction rule.** Every local initialized at declaration; every pointer guarded before deref; NULL/negative paths pass NULL then ASSERT the returned `cdb_status`; zero new warnings under strict flags (FR8/AC9).
- **ADR-005 — Function-name = AC named site.** Five `RUN_TEST` functions map 1:1 to AC5–AC9 for behavioral-gate traceability; names frozen to the ideation `sites:`.
- **ADR-006 — Open questions resolved for this step:** numeric per-file target = **strictly-increasing (AC1) is sufficient** for this ratchet increment; nodeid convention = **ctest target name** (`test_cdb_vec_ratchet`) with Unity function names as the per-AC sites.

## 7. Test / gate status
Not yet implemented (design phase). Definition of done: new file compiles warning-clean under strict flags, full suite + `test_cdb_vec_ratchet` pass, repo cpp line-coverage gate PASS with positive `cdb_vec.c` delta, `tests/CMakeLists.txt` diff = exactly one line, `src/` diff empty (or AC10-justified). **No gate requests pending; no further delegation needed** (single small module).

## 8. Module manifest

```json
{"modules": [
  {"name": "vec_ratchet_tests", "paths": ["tests/test_cdb_vec_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity coverage suite for src/cdb_vec.c (#18 ratchet): in-memory faultenv/pager harness plus five RUN_TEST sites test_cdb_vec_ratchet_decode_corrupt (AC5), test_cdb_vec_ratchet_open_create_reject (AC6), test_cdb_vec_ratchet_elem_measure_edges (AC7), test_cdb_vec_ratchet_block_graph_edges (AC8), test_cdb_vec_ratchet_abuse_paths (AC9) driving error/edge/branch + negative/abuse paths; register with exactly one appended cdb_add_test(test_cdb_vec_ratchet) line in tests/CMakeLists.txt and no other CMake change; zero src/ behavior change unless an AC10-justified testability/UB seam is unavoidable; gate hygiene: init every local at declaration, guard every pointer before deref, NULL-then-assert-status.", "depends_on": []}
]}
```

Single module by design (§1): one atomic test file + its one-line registration, disjoint from all other repo paths, no peer touches these files. One engineer slice.