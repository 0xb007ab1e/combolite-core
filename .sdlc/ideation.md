# Requirements Spec — combolite-core #65: general `cdb_math_mat_det` (dim ≥ 4)

> Brownfield change to combolite-core math module. EPIC #32 / issue #65, closing the #40 FR5 dim-3 cap.

## Files to touch (and why)
- **`src/cdb_math.c`** — add the general LU/Gaussian determinant path to `cdb_math_mat_det`; update its doc-comment header. (Primary site.)
- **`src/cdb_math.h`** — keep the declaration unchanged; update the doc-comment / contract text for the new dim-≥4 behavior and documented cap.
- **`tests/test_math_mat_det_general.c`** — the #65 test cases (red→green against pre-#65 `CDB_E_UNSUPPORTED`).
- *(No signature change; no new files; no restructuring.)*

## 1. Problem & business outcome
`cdb_math_mat_det` returns `CDB_E_UNSUPPORTED` for any square matrix of dim ≥ 4, forcing callers doing linear-algebra work to drop out of the library. **Outcome:** the BLAS-class math surface computes determinants for arbitrary square dimensions (up to the documented cap), removing the dim-3 ceiling. **Success metric:** `cdb_math_mat_det` returns `CDB_OK` with a correct determinant for 100% of valid square inputs 1 ≤ dim ≤ cap (previously only dim ≤ 3); zero regressions in the existing math suite.

## 2. Scope & non-goals
**In:** general determinant via LU decomposition (Gaussian elimination with partial pivoting) for dim 4..cap; singular-matrix handling; doc-comment update; tests.
**Non-goals:** no change to the `(m, dim, out)` signature or return-code vocabulary; no heap allocation (stay zero-heap); no new public API; no raising/removing the max-dim cap as a feature; no other math functions; no change to the dim ≤ 3 fast paths; no SIMD/perf optimization work.

## 3. Stakeholders & users
- **Users:** C callers of combolite-core's math module.
- **Owner / sign-off:** combolite-core maintainer (repo owner). Reviewer: security-aware review (input-validation / memory-safety relevant).

## 4. Functional requirements
- **FR1** — For a valid square matrix of dim 4 ≤ dim ≤ cap, `cdb_math_mat_det` computes the determinant via LU with partial pivoting and returns `CDB_OK` (not `CDB_E_UNSUPPORTED`).
- **FR2** — Partial pivoting selects the largest-magnitude pivot per column; the permutation sign is tracked (each row swap flips it).
- **FR3** — A singular matrix (zero/near-zero pivot column within tolerance) returns determinant `0.0` with `CDB_OK` — a valid result, not an error.
- **FR4** — Existing dim 1/2/3 results are preserved exactly (byte-for-byte) via the unchanged direct formulae.
- **FR5** — Boundary handling is fail-closed and precedes any dim-derived sizing/indexing: `dim == 0` and `dim > cap` return `CDB_E_UNSUPPORTED`; `NULL m` or `NULL out` returns `CDB_E_INVALID_ARG`.
- **FR6** — Implementation stays zero-heap (bounded stack scratch) and C99, matching combolite-core style; the function doc-comment header documents the new behavior and the cap.

## 5. Acceptance criteria

AC1: a known 4×4 matrix returns the correct determinant with `CDB_OK` (not `CDB_E_UNSUPPORTED`).
    sites: cdb_math_mat_det
    tests: tests/test_math_mat_det_general.c::test_det_4x4_known

AC2: a known 5×5 matrix returns the correct determinant with `CDB_OK`.
    sites: cdb_math_mat_det
    tests: tests/test_math_mat_det_general.c::test_det_5x5_known

AC3: a cleanly singular dim-4 matrix (linearly dependent row) returns determinant `0.0` with `CDB_OK`.
    sites: cdb_math_mat_det
    tests: tests/test_math_mat_det_general.c::test_det_singular_is_zero

AC4: the dim-3 path (Rule of Sarrus) remains unchanged and byte-for-byte identical; existing small-dim tests still pass.
    sites: cdb_math_mat_det
    tests: tests/test_math_mat_det_general.c::test_det_3x3_continuity, tests/test_math_mat_det_cap_f40.c::*

AC5: `dim == cap + 1` returns `CDB_E_UNSUPPORTED` (fail closed, no scratch overrun / no size-overflow).
    sites: cdb_math_mat_det
    tests: tests/test_math_mat_det_general.c::test_det_above_cap_unsupported

AC6: `NULL m` or `NULL out` returns `CDB_E_INVALID_ARG`.
    sites: cdb_math_mat_det
    tests: tests/test_math_mat_det_general.c::test_det_null_args

AC7: the code builds clean under the project's `-Werror -Wconversion` and the test suite passes under ASan/UBSan.

AC8: `cdb_math_mat_det`'s doc-comment header documents the dim-≥4 LU path, the singular→`0.0` contract, and the max-dim cap.

## 6. Data classification
- **Caller-supplied matrix / output determinant** — in-memory, caller-owned numeric floats. **Classification: internal / non-sensitive.** No PII/PHI/cardholder/restricted data. No persistence, no logging, no network, no telemetry. No retention obligations.

## 7. Security, privacy & compliance requirements
- **Input validation / fail-closed (complete mediation):** validate `m`/`out` for `NULL` and bound `dim` *before* any dim-derived allocation or indexing.
- **Memory safety (critical for this change):** fixed stack scratch sized by the cap; the cap check precedes any `dim*dim` sizing so an over-large dim cannot overflow the size computation (**CWE-190**) or overrun the scratch (**CWE-787**). Must be clean under ASan/UBSan.
- **Numeric correctness:** accumulate in `double`; partial pivoting for stability; singular detection within an explicit tolerance (`@rules/topic-numeric-correctness.md`).
- **Trust boundary (flag for design):** `cdb_math_mat_det` is a library boundary consuming untrusted caller input — the architect should confirm the bounded-scratch + pre-sizing-validation design fully closes the integer-overflow / buffer-overrun path. No other trust boundaries introduced.
- **Compliance:** none in play (no regulated data). Standard C secure-coding (CERT/CWE) applies.

## 8. Assumptions, risks & open questions
- **Assumption:** the max-dim cap (currently 32) is retained as-is; raising it is out of scope. *(Confirm with maintainer.)*
- **Assumption:** `CDB_E_UNSUPPORTED` remains the correct return for `dim == 0` and `dim > cap` (not `CDB_E_INVALID_ARG`), preserving the #40 contract.
- **Risk (numeric):** float-equality assertions (`TEST_ASSERT_EQUAL_FLOAT`) on LU results may be sensitive to accumulation error — chosen test matrices must have exactly representable determinants, or tolerance-based assertions are needed. *Open question: confirm the test oracle tolerance is adequate for the 4×4/5×5 fixtures.*
- **Risk (continuity):** AC4 requires the dim ≤ 3 paths be left untouched; any refactor that routes small dims through LU would violate byte-for-byte preservation — must not do so.