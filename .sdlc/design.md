Everything is already in place and warning-clean. Here's the design.

---

# Design — combolite-core #65: general `cdb_math_mat_det` (dim ≥ 4)

## Status: already implemented at worktree HEAD
The #65 change is **committed and merged** on this branch (`aa08415` feat, `c56f34c` merge). The only working-tree delta vs `main` is `.sdlc/ideation.md`. This document is the architect's as-built design record and conformance confirmation; the smallest coherent change the brief asks for is **already present**, so no further source edit is required unless QA finds a gap.

## Problem & change
`cdb_math_mat_det(const float *m, size_t dim, float *out)` historically computed determinants only for dim ≤ 3 (direct formulae / Rule of Sarrus) and returned `CDB_E_UNSUPPORTED` for dim ≥ 4. #65 adds a **general LU decomposition (Gaussian elimination with partial pivoting)** path for 4 ≤ dim ≤ cap, with the dim ≤ 3 fast paths untouched.

## Components & interfaces (no signature or vocabulary change)
- **`src/cdb_math.h`** — public contract. Declaration `cdb_status cdb_math_mat_det(const float *m, size_t dim, float *out)` unchanged; doc-comment updated to state the dim-≥4 LU behavior and the documented cap.
- **`src/cdb_math.c`** — single implementation site `cdb_math_mat_det` (the AC `sites:` name). Local `#define CDB_MATH_MAT_DET_MAX_DIM 32` sizes the fixed scratch.
- **`tests/test_math_mat_det_general.c`** — #65 red→green suite (6 cases), registered via `cdb_add_test` in `tests/CMakeLists.txt:118`.

## Data flow (functional core, pure, zero-heap)
```
caller floats m[dim*dim] ──▶ cdb_math_mat_det
   1. NULL guard (m,out)                      ─▶ CDB_E_INVALID_ARG
   2. dim==1/2/3 → direct formulae (unchanged)─▶ CDB_OK  (byte-for-byte preserved)
   3. dim<4 || dim>MAX_DIM → fail closed      ─▶ CDB_E_UNSUPPORTED   (BEFORE any sizing)
   4. copy m→double lu[MAX_DIM*MAX_DIM] (stack); per column:
        partial-pivot (max |col| in rows≥col); maxmag<eps ⇒ *out=0.0, CDB_OK (singular);
        swap rows (flip det sign); det*=pivot; eliminate below
   5. *out = (float)det                       ─▶ CDB_OK
```
No heap, no I/O, no logging, no globals — a pure numeric core; accumulation in `double`, narrowed to `float` only at the boundary.

## Trust boundary — STRIDE (library boundary consuming untrusted caller input)
Single boundary: caller → function. No new boundaries introduced.
- **S/R** — N/A (pure in-process compute; no identity, no auditable event).
- **T (Tampering)** — scratch is a private stack copy; caller `m` read-only (`const`). No shared state to tamper.
- **I (Info disclosure)** — operates only on caller-owned internal floats; no persistence/telemetry. Classification internal/non-sensitive.
- **D (DoS)** — bounded: work is O(dim³) with dim ≤ 32; scratch fixed at 8 KiB stack. **The cap check (`dim > MAX_DIM`) precedes any `dim*dim` sizing/indexing**, so an over-large dim cannot be used to blow compute or scratch.
- **E (Elevation / memory safety — the critical one)** — ordering is the mitigation: all four guards (NULL, small-dim fast paths, `dim<4`, `dim>MAX_DIM`) run **before** the `dim*dim` loop. An attacker-chosen `dim` can neither overflow the size computation (**CWE-190**) nor overrun the fixed `lu[]` scratch (**CWE-787**); `dim==0` falls through to the `dim<4` fail-closed branch. Confirmed clean under `-Werror -Wconversion` (verified: `fsyntax-only` EXIT=0); ASan/UBSan runtime is QA's gate.

**Architect confirmation (per spec §7):** the bounded-stack-scratch + validate-before-sizing design fully closes the integer-overflow / buffer-overrun path for this boundary.

## Key ADR decisions
- **ADR-1: LU with partial pivoting over cofactor expansion.** Cofactor is O(n!) and numerically naive; LU is O(n³), numerically stable with partial pivoting, standard. Determinant = permutation sign × ∏ pivots.
- **ADR-2: Fixed stack scratch, zero-heap, dim-capped at 32.** Preserves the library's no-allocation invariant; cap bounds stack to 8 KiB and gives a deterministic guard that precedes sizing. Raising/removing the cap is explicitly out of scope.
- **ADR-3: Singular ⇒ `0.0` + `CDB_OK`, not an error.** A zero/near-zero pivot column (|pivot| < eps=1e-12) is a valid determinant of zero, not a failure — matches mathematical contract and avoids leaking numeric state into the return vocabulary.
- **ADR-4: Preserve dim ≤ 3 paths byte-for-byte.** Small dims keep their direct formulae; LU is reached only for dim ≥ 4. Routing small dims through LU would break AC4 continuity, so it is deliberately not done.
- **ADR-5: `CDB_E_UNSUPPORTED` for `dim==0` and `dim>cap`; `CDB_E_INVALID_ARG` for NULL.** Retains the #40 FR5 return-code contract.

## AC → site/test traceability (consistent with implemented names)
| AC | site | test (as implemented) |
|----|------|-----------------------|
| AC1 4×4 known | `cdb_math_mat_det` | `test_det_4x4_known` |
| AC2 5×5 known | `cdb_math_mat_det` | `test_det_5x5_known` |
| AC3 singular⇒0 | `cdb_math_mat_det` | `test_det_singular_is_zero` |
| AC4 dim-3 continuity | `cdb_math_mat_det` | `test_det_3x3_continuity` + `test_math_mat_det_cap_f40.c::*` |
| AC5 above-cap unsupported | `cdb_math_mat_det` | `test_det_above_cap_unsupported` |
| AC6 NULL args | `cdb_math_mat_det` | `test_det_null_args` |
| AC7 warning/sanitizer clean | — | build gate (TU `-Werror -Wconversion` confirmed) |
| AC8 doc-comment | `cdb_math_mat_det` header | `src/cdb_math.c:917-925`, `src/cdb_math.h:174` |

> Note: the ideation `tests:` names (`test_det_4x4_known`, etc.) differ from the brief's placeholder names (`test_mat_det_dim4_lu`, …); the **ideation spec is authoritative** and matches the real test symbols — traceability lines up against those.

## Files to touch (brownfield — already touched by the merged commits)
- `src/cdb_math.c` — LU path + doc header (done).
- `src/cdb_math.h` — contract doc text (done).
- `tests/test_math_mat_det_general.c` — 6 ACs (done); registered in `tests/CMakeLists.txt`.
No other files; no restructuring; public API and passing tests preserved.

## Gate status
- `-Werror -Wconversion -Wall -Wextra` on `src/cdb_math.c`: **clean** (verified, EXIT 0).
- Full ASan/UBSan test run + coverage: **QA phase** — no code change pending from architecture.

## Further-delegation needs
None. Change is complete, small, and self-contained; no additional engineer slices required.

## Module manifest
Brownfield: these name the existing files the change touches (as single-module slices), not a greenfield decomposition.

```json
{"modules": [
  {"name": "math_core", "paths": ["src/cdb_math.c", "src/cdb_math.h"], "purpose": "general LU/Gaussian-elimination determinant path (dim>=4, partial pivoting, zero-heap bounded scratch, singular=>0.0) in cdb_math_mat_det; doc-comment header + cap contract updated; dim<=3 fast paths preserved byte-for-byte", "depends_on": []},
  {"name": "math_mat_det_tests", "paths": ["tests/test_math_mat_det_general.c"], "purpose": "#65 red->green suite for cdb_math_mat_det: test_det_4x4_known, test_det_5x5_known, test_det_singular_is_zero, test_det_3x3_continuity, test_det_above_cap_unsupported, test_det_null_args (registered in tests/CMakeLists.txt)", "depends_on": ["math_core"]}
]}
```