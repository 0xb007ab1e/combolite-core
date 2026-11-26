I have full ground truth. Here is the design.

---

# Design — `cdb_colenc.c` Coverage-Ratchet Test Increment (refs #18)

## 1. Context & constraints
Brownfield, **tests-only** increment on `combolite-core`. One new Unity test file raises C line/branch coverage of `src/cdb_colenc.c` toward 100% by exercising residual error/edge/branch paths, with explicit negative/abuse assertions at the decoder trust boundary. **Zero `src/` change** (fail-closed: if a path proves unreachable through the public API, STOP and escalate — do not add a seam). Exactly one `cdb_add_test` line added to `tests/CMakeLists.txt`.

## 2. Components & interfaces
Single buildable unit: `tests/test_cdb_colenc_ratchet.c`, a standalone Unity executable registered by `cdb_add_test`, linked against `combolite` + `unity` + `combolite_testing` (existing harness, no new deps). It drives **only the public API** declared in `src/cdb_colenc.h`:

| Public symbol under test | Residual paths targeted |
|---|---|
| `cdb_colenc_encode` / `cdb_colenc_encode_as` → `encode_impl` | arg-guard block (L718–721) + `n==0 && values_len!=0` (L726–727) |
| `cdb_colenc_reader_init` | guard block (L901), invalid-tag via `normalize_tag` |
| `cdb_colenc_next` → `parse_item` | `p==NULL` guard (L279–280); sticky-error early return (L930–931) |
| `cdb_colenc_reader_finish` | partial-read `i!=n` → `CDB_E_STATE` (L1023–1024) |
| `cdb_colenc_validate` → `init_bitpack` | timestamp `len<1` (L862); post-min `pos>=len` (L875); min-varint decode-fail propagation (L869) |

Conventions mirror `test_colenc.c`: file-static buffers (`vals`/`out`/`scr`), `setUp` resets state, `tearDown` empty, `UNITY_BEGIN/RUN_TEST/UNITY_END` in `main`. **Hygiene (AC9):** every local initialized at declaration; every pointer guarded before deref; for NULL/negative cases pass `NULL`/bad arg then `TEST_ASSERT_EQUAL_INT` the returned typed status (never deref the out-params).

## 3. Data flow
`in-test literal bytes / writer-built column → public cdb_colenc_* entry → internal static path (encode_impl | reader_init | next | finish | init_bitpack | parse_item) → typed cdb_status return → TEST_ASSERT`. All inputs are synthetic literals constructed in-process. No network/clock/filesystem/shared mutable state across cases → hermetic & deterministic (AC9). Data classification: **internal**, no PII.

## 4. Trust boundaries (STRIDE)
Boundary re-confirmed, **not** newly introduced: `cdb_colenc_reader_init`/`next`/`validate` over attacker-controlled `data,len`. The increment *adds assertions* that the boundary fails closed.

- **S**poofing — n/a (no identity at this layer).
- **T**ampering — malformed/truncated/non-canonical chunk bytes. Asserted: `CDB_E_TRUNCATED` / `CDB_E_MALFORMED` / `CDB_E_NOT_CANONICAL` returned, never a wrong-but-accepted decode (AC5, residual sweep).
- **R**epudiation — n/a.
- **I**nformation disclosure / **E**levation — a `NULL` item buffer must not be dereferenced. AC3 proves `parse_item`’s `p==NULL` guard returns `CDB_E_INVALID_ARG` fail-closed (no UB deref) — the #23/F5c abuse path.
- **D**enial of service — arithmetic-overflow guards (`packed_bytes`, `dict_table_words`) on absurd `n`; treated as **justified residual** (unreachable within host memory), recorded per AC6, not force-covered.

No STRIDE re-check triggered because no `src`/seam change is proposed. If one becomes necessary → gate request (see ADR-003).

## 5. Key decisions (ADRs)
- **ADR-001 — Tests-only, public-API-only reachability; escalate seams.** No `src/cdb_colenc.c` edit. Every targeted path is reached through the public API (verified: `parse_item` NULL guard via `data==NULL,len==0,n>0`; `init_bitpack` edges via crafted `validate` inputs). If gcov (FR6) surfaces a genuinely unreachable reachable-looking branch, it becomes an Open Question / **gate request**, never a silent src change (fail-closed, master §2).
- **ADR-002 — One file + one registration line.** New `tests/test_cdb_colenc_ratchet.c`; a single `cdb_add_test(test_cdb_colenc_ratchet)` placed in the **active** region adjacent to `cdb_add_test(test_colenc)` (≈ line 122) — not inside the `CDB_ACCEL_VULKAN`-guarded block. `tests/CMakeLists.txt` differs from baseline by exactly that one line (AC7). No edits to `test_colenc.c` or other tests (no re-coverage for its own sake).
- **ADR-003 — `NULL + 0` sanitizer risk is surfaced, not worked around in src.** AC3 reaches the guard via `r->data + r->pos == NULL + 0`. Under strict UBSan `pointer-overflow` this *may* fire. Since the guard was authored for exactly this path and the suite already builds under the project sanitizers, it is expected to pass; if it does fire, the engineer **stops** and records it as a justified residual + Open Question (ADR-001) rather than editing src or relaxing flags. **Risk flagged to coordinator.**
- **ADR-004 — Hygiene codified as review/sanitizer gate.** Init-at-declaration + guard-before-deref + hermeticity are enforced by the strict-warning/sanitizer build (AC7) and review (AC9), consistent with `topic-deterministic-gates`.
- **ADR-005 — Justified residuals documented.** Overflow guards on absurd `n` left uncovered with a one-line justification in the test file header + the returned summary; **Open Question** for the coordinator: does the #18 ratchet demand literal 100% (forcing a seam) or accept documented-unreachable residuals, and what is the exact recorded baseline for AC8’s concrete number?

## 6. Test-function map (sites — kept consistent with ideation ACs)
`test_encode_arg_guards` (AC1/FR1) · `test_reader_init_arg_guards` (AC2/FR2) · `test_parse_item_null_guard` (AC3/FR3) · `test_reader_lifecycle_errors` (AC4/FR4, covers both partial-finish `CDB_E_STATE` and sticky-error re-`next`) · `test_init_bitpack_truncation` (AC5/FR5, 3 sub-cases: ts `len<1`, `pos>=len`, min-varint fail) · `test_residual_branches` (AC6/FR6, filled from gcov; if empty, asserts the justified-residual set with a cited comment — not vacuous) · `main` (AC7, `UNITY_BEGIN..END` + `RUN_TEST` each).

## 7. Verification
Local only (CI hold in force): configure with sanitizers + strict warnings, build the new target, `ctest -R test_cdb_colenc_ratchet`, then run the gcov/#18 ratchet to confirm `src/cdb_colenc.c` coverage ≥ baseline and `git diff --stat src/` is empty (AC8). Gated actions (commit/push) → returned to coordinator.

## 8. Further-delegation / gate status
Single small slice → **no additional engineers needed** (one file = one engineer; parallel-edit atomicity trivially satisfied). Gate requests awaiting human/coordinator: (a) AC8 baseline number + literal-100% policy (ADR-005), (b) any UBSan `NULL+0` fallout or unreachable branch (ADR-001/003). No commit/push performed.

---

## MODULE MANIFEST

```json
{"modules": [
  {"name": "colenc_ratchet_tests", "paths": ["tests/test_cdb_colenc_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity test file tests/test_cdb_colenc_ratchet.c targeting residual error/edge/branch paths of src/cdb_colenc.c (no src change), with sites test_encode_arg_guards (AC1), test_reader_init_arg_guards (AC2), test_parse_item_null_guard (AC3), test_reader_lifecycle_errors (AC4), test_init_bitpack_truncation (AC5), test_residual_branches (AC6), and main (AC7); plus exactly one cdb_add_test(test_cdb_colenc_ratchet) line added to tests/CMakeLists.txt adjacent to cdb_add_test(test_colenc) in the active (non-accel-guarded) region. Locals init-at-declaration, pointers guarded before deref, NULL/negative paths pass NULL then assert the typed status; deterministic and hermetic.", "depends_on": []}
]}
```

Single disjoint module — one file plus its one-line registration, built and run as one engineer slice.