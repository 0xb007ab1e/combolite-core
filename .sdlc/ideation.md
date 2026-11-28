# Requirements Spec — Audit #81: Harden 5 Remaining Unguarded `(float)` Narrowing Casts in `cdb_math.c`

## 1. Problem & business outcome
`src/cdb_math.c` has 5 scalar-result sites that compute a `double`, narrow it to `float`, write `*out`, and return `CDB_OK` **without** a finiteness/range guard (CWE-197 numeric truncation, CWE-681 incorrect conversion). On overflow or a non-finite propagating input, the function ships `Inf`/`NaN` behind the success code — indistinguishable from a real result, silently corrupting downstream geometry/signal/matrix computations. Same defect class fixed at the dim-≥4 LU path in #79/#80.

**Outcome (measurable):** 0 of the 5 remaining sites return `CDB_OK` with a non-finite `*out`; every such case fail-closes to `CDB_E_OVERFLOW` with `*out` untouched. Defect-class count for this file drops to 0 (all `*out = (float)…; return CDB_OK;` scalar sites guarded). Full `ctest` green under `core-cpu-debug` (ASan+UBSan).

## 2. Scope & non-goals
**In scope:** the 5 scalar-result sites, `src/cdb_math.c` only, mirroring the #80 guard pattern (~line 1021); one regression test per site.
- S1 `cdb_math_vec_dot` (~784) `*out = (float)acc;`
- S2 `cdb_math_vec_distance` (~828) `*out = (float)sqrt(acc);`
- S3 `cdb_math_mat_det` dim==2 (~945) `*out = (float)(a*d - b*c);`
- S4 `cdb_math_mat_det` dim==3 (~954) `*out = (float)det;`
- S5 `cdb_math_mat_trace` (~1040) `*out = (float)acc;`

**Non-goals (explicit — prevent scope creep):**
- NO changes to per-element/array writes (`out[i]`, `out[r]`, `out[r*b_cols+c]` at ~569/584/603/620/694–697/739/873/890) — different shape, not a scalar result behind `CDB_OK`.
- NO changes to #79/#80's already-fixed dim-≥4 LU path.
- NO math/algorithm change; behavior for finite results unchanged.
- NO other files; NO unrelated refactor; NO new source files.

## 3. Stakeholders & users
- **Users:** downstream callers of `cdb_math` vector/matrix APIs relying on `CDB_OK` meaning a valid finite result.
- **Author/owner:** johnannis@fablabfortsmith.org.
- **Sign-off:** SSDLC verification gate (red→green replay + behavioral traceability gate) + security-focused review (data-handling/correctness change).

## 4. Functional requirements
- **FR1** Each of S1–S5 computes `result` as the existing expression narrowed to `float`, and if `!isfinite(result)` returns `CDB_E_OVERFLOW` **without** writing `*out`.
- **FR2** On a finite result, each site writes `*out = result` and returns `CDB_OK` — identical to today for all finite inputs (incl. a legitimately-zero determinant → `CDB_OK`).
- **FR3** `*out` is written **only** on the success path (write-on-success-only) at every one of S1–S5.
- **FR4** Each site has one deterministic regression test proving red (pre-fix: `CDB_OK` + non-finite `*out`) → green (post-fix: `CDB_E_OVERFLOW` + `*out` untouched via sentinel).
- **FR5 (non-behavioral)** `src/cdb_math.c` is emitted as a complete translation unit — every existing declaration/function present, no elision placeholder/fragment/diff-as-source — and compiles whole.

## 5. Acceptance criteria

AC1: `cdb_math_vec_dot` (S1 ~784) returns `CDB_E_OVERFLOW` and leaves `*out` at its pre-call sentinel when the narrowed `acc` is non-finite/overflowing; returns `CDB_OK` with the finite value otherwise.
    sites: cdb_math_vec_dot
    tests: tests/test_math_overflow.c::test_vec_dot_overflow_signals_error

AC2: `cdb_math_vec_distance` (S2 ~828) returns `CDB_E_OVERFLOW` and leaves `*out` untouched when the narrowed `(float)sqrt(acc)` result is non-finite (deterministic trigger: `acc` already non-finite so the non-finite propagates through `sqrt`); returns `CDB_OK` with the finite value otherwise.
    sites: cdb_math_vec_distance
    tests: tests/test_math_overflow.c::test_vec_distance_overflow_signals_error

AC3: `cdb_math_mat_det` dim==2 path (S3 ~945) returns `CDB_E_OVERFLOW` and leaves `*out` untouched when `(float)(a*d - b*c)` is non-finite/overflowing; a finite (incl. zero) determinant still returns `CDB_OK` with the value.
    sites: cdb_math_mat_det
    tests: tests/test_math_overflow.c::test_mat_det2_overflow_signals_error

AC4: `cdb_math_mat_det` dim==3 path (S4 ~954) returns `CDB_E_OVERFLOW` and leaves `*out` untouched when `(float)det` is non-finite/overflowing; a finite (incl. zero) determinant still returns `CDB_OK` with the value.
    sites: cdb_math_mat_det
    tests: tests/test_math_overflow.c::test_mat_det3_overflow_signals_error

AC5: `cdb_math_mat_trace` (S5 ~1040) returns `CDB_E_OVERFLOW` and leaves `*out` untouched when the narrowed `acc` is non-finite/overflowing; returns `CDB_OK` with the finite value otherwise.
    sites: cdb_math_mat_trace
    tests: tests/test_math_overflow.c::test_mat_trace_overflow_signals_error

AC6: Every one of S1–S5 writes `*out` only on the `CDB_OK` path — each overflow test asserts the pre-written sentinel in `*out` is unchanged after the `CDB_E_OVERFLOW` return (write-on-success-only).
    sites: cdb_math_vec_dot, cdb_math_vec_distance, cdb_math_mat_det, cdb_math_mat_trace
    tests: tests/test_math_overflow.c::test_vec_dot_overflow_signals_error, tests/test_math_overflow.c::test_vec_distance_overflow_signals_error, tests/test_math_overflow.c::test_mat_det2_overflow_signals_error, tests/test_math_overflow.c::test_mat_det3_overflow_signals_error, tests/test_math_overflow.c::test_mat_trace_overflow_signals_error

AC7: Finite-result behavior is unchanged at all 5 sites — a finite input (incl. a legitimately-zero determinant) returns `CDB_OK` with the same `*out` value as pre-fix.
    sites: cdb_math_vec_dot, cdb_math_vec_distance, cdb_math_mat_det, cdb_math_mat_trace
    tests: tests/test_math_overflow.c::test_math_overflow_sites_finite_unchanged

AC8: Each regression test exhibits red→green: run against the merge-base it FAILS (site returns `CDB_OK` with non-finite `*out`); run against the fix it PASSES (`CDB_E_OVERFLOW`, `*out` untouched). An errored/skipped replay counts as fail.
    sites: cdb_math_vec_dot, cdb_math_vec_distance, cdb_math_mat_det, cdb_math_mat_trace
    tests: tests/test_math_overflow.c::test_vec_dot_overflow_signals_error, tests/test_math_overflow.c::test_vec_distance_overflow_signals_error, tests/test_math_overflow.c::test_mat_det2_overflow_signals_error, tests/test_math_overflow.c::test_mat_det3_overflow_signals_error, tests/test_math_overflow.c::test_mat_trace_overflow_signals_error

AC9: `src/cdb_math.c` is a complete translation unit after the change — no elision placeholder / region / fragment / diff-as-source; byte-for-byte every pre-existing declaration and function still present (diff shows only the 5 guarded sites); file compiles whole. (non-behavioral — verified by build + full-file diff review)

AC10: No files other than `src/cdb_math.c`, the math test file, and (if a new test file) `tests/CMakeLists.txt` are modified; no stray files added. (non-behavioral — verified by `git diff --name-only`)

AC11: Full `ctest` is green under the `core-cpu-debug` profile (ASan + UBSan), confirming no new UB (e.g. the narrowing/overflow path) and no regressions. (non-behavioral — verified by CI/local gate run)

## 6. Data classification
- **Numeric compute inputs/outputs** (vectors, matrices, scalars) — **internal**; no PII/PHI/cardholder/restricted data. No personal data touched. No retention/privacy obligations triggered.
- **Test fixtures** — synthetic constants (e.g. `1e20f` diagonal, non-finite `acc`) — **public**.

## 7. Security, privacy & compliance requirements
- **Fail-closed correctness (primary):** an unrepresentable/non-finite narrowed result MUST signal `CDB_E_OVERFLOW`, never ship `Inf`/`NaN` behind `CDB_OK`. This is a correctness/integrity control (CWE-197, CWE-681; master §2 fail-closed).
- **No silent data corruption:** `*out` MUST NOT be mutated on the error path (prevents callers consuming stale/garbage on a signaled error).
- **Abuse/misuse case to cover:** attacker- or sensor-supplied extreme magnitudes (overflow) or a non-finite propagating upstream value reaching these functions — must be rejected, not silently propagated. Covered by the per-site overflow tests.
- **Trust boundary to flag for design (architect models, not here):** these are library functions over untrusted numeric input; the input→narrowing-cast boundary is where the finiteness guard enforces the invariant. No new trust boundary added.
- **No regulated-data regime** (no GDPR/HIPAA/PCI) in play. 
- **Supply chain/privacy:** unchanged — no new dependencies, no data flows.

## 8. Assumptions, risks & open questions
- **Assumption (confirmed by code read):** site→function mapping is S1=`cdb_math_vec_dot`, S2=`cdb_math_vec_distance`, S3/S4=`cdb_math_mat_det` (dim 2 / dim 3), S5=`cdb_math_mat_trace`; `CDB_E_OVERFLOW` and the #80 guard pattern (~line 1021) already exist in-file.
- **Assumption:** line numbers drift — engineer confirms by the exact `*out = (float)…; return CDB_OK;` expression, not line number (SCOPE GUARD).
- **Risk — S2 (`sqrt`) trigger (needs decision before test authoring):** `sqrt` shrinks magnitude, so a finite large `acc` won't overflow after the root. **Decision:** feed an already-non-finite `acc` (or one yielding non-finite `result`) so the guard provably fires on a propagating non-finite — pick the deterministic input that makes `!isfinite(result)` true. Owner: engineer, at test authoring.
- **Risk:** accidentally guarding an array/per-element site out of scope → mitigated by AC10 (`git diff --name-only` + diff review) and the explicit non-goal list.
- **Risk:** file-integrity regression (cf. the `cdb_pager.h` 302→53 gutting incident) → mitigated by AC9 (whole-file emission + compile).
- **Open question:** new test file (`tests/test_math_overflow.c`, needs `tests/CMakeLists.txt` registration) vs. appending to the existing `tests/test_math_*.c`. Named sites/tests above assume a new `test_math_overflow.c`; architect/engineer may fold into the existing math test file and rename test ids accordingly — the requirement→site→test links update to the final names.

Refs #79/#80; closes #81.