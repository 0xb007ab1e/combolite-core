Confirmed all 5 sites and the #80 reference pattern (line 1021). Design below.

---

# Design — Audit #81: Harden 5 Unguarded `(float)` Narrowing Casts in `cdb_math.c`

**DSP header** · dsp: 1.0.0 · type: design · refs: #79 #80 · closes: #81 · author: johnannis@fablabfortsmith.org

## 1. Summary
Pure defensive-hardening change, one defect class (CWE-197 numeric truncation / CWE-681 incorrect conversion). Five scalar-result functions in `src/cdb_math.c` compute a `double`, narrow to `float`, write `*out`, and return `CDB_OK` with **no finiteness guard** — shipping `Inf`/`NaN` behind the success code. Fix mirrors the already-landed #80 guard (line 1021): compute `result`, reject non-finite with `CDB_E_OVERFLOW`, write `*out` only on success. No math change, no new trust boundary, no new dependency.

## 2. Components & interfaces (unchanged signatures — behavior hardened)
All five keep their exact public signatures; only the terminal write-and-return is guarded. Interface contract is **strengthened, not broken**: a result previously returned as `CDB_OK`+non-finite now returns `CDB_E_OVERFLOW` with `*out` untouched. Finite results are byte-identical.

| Site | Function (prototype in `src/cdb_math.h`) | Narrowed expression | Guard trigger |
|---|---|---|---|
| S1 | `cdb_status cdb_math_vec_dot(const float *u, const float *v, size_t n, float *out)` | `(float)acc` | overflow of accumulated dot product |
| S2 | `cdb_status cdb_math_vec_distance(const float *u, const float *v, size_t n, float *out)` | `(float)sqrt(acc)` | **non-finite propagating `acc`** (sqrt shrinks magnitude; deterministic trigger = already-non-finite `acc`) |
| S3 | `cdb_status cdb_math_mat_det(const float *m, size_t dim, float *out)` dim==2 | `(float)(a*d - b*c)` | overflow of 2×2 determinant |
| S4 | `cdb_status cdb_math_mat_det(const float *m, size_t dim, float *out)` dim==3 | `(float)det` | overflow of 3×3 determinant |
| S5 | `cdb_status cdb_math_mat_trace(const float *m, size_t dim, float *out)` | `(float)acc` | overflow of accumulated trace |

**Canonical guard shape** (applied verbatim per site, preserving each site's own expression):
```c
float result = (float)<existing-expression>;
if (!isfinite(result))
    return CDB_E_OVERFLOW;   /* *out untouched — CDB_OK-only output contract */
*out = result;
return CDB_OK;
```
Existing `NULL`-arg checks, loops, and algebra are unchanged; the legitimately-zero determinant stays finite → `CDB_OK`.

## 3. Data flow
```
caller float[] (untrusted magnitudes, possibly non-finite)
      │
      ▼ accumulate/compute in double  ── existing, unchanged
      ▼ narrow:  float result = (float)expr
      ▼ GUARD:   isfinite(result)? ──no──▶ return CDB_E_OVERFLOW  (*out NOT written)
      │ yes
      ▼ *out = result ; return CDB_OK          ──▶ caller consumes a proven-finite value
```
The finiteness check is the single mediation point at the `double→float` narrowing boundary (the only place the invariant can be violated).

## 4. Trust boundaries — STRIDE
One boundary, unchanged in topology: **untrusted numeric input → library narrowing cast**. These are leaf library functions (no I/O, no auth, no persistence, no concurrency). STRIDE over that boundary:

- **S**poofing — N/A (no identity/transport).
- **T**ampering — **in scope.** A tampered/extreme input magnitude (or an upstream-propagated `Inf`/`NaN`) currently tampers the *result semantics*: a garbage value passes as a valid answer. Guard = integrity control: the output is now provably finite or the call fails. **Mitigated** by `isfinite` + write-on-success-only.
- **R**epudiation — N/A (no audit surface at this layer).
- **I**nformation disclosure — N/A (no secrets; inputs/outputs classified **internal**, non-finite-ness is not sensitive).
- **D**enial of service — negligible/positive: guard is O(1), adds no unbounded work; it *prevents* silent corruption-cascades downstream. Bounded, deterministic.
- **E**levation of privilege — N/A (no privilege transition).

**Residual risk:** none added. Finite results unchanged (regression-tested, AC7). Primary control is **fail-closed correctness** (master §2): an unrepresentable result is an error, never a silent `Inf`/`NaN` behind `CDB_OK`.

## 5. Key ADR decisions
- **ADR-0081-1 — Fail closed on non-finite narrowing.** Signal `CDB_E_OVERFLOW` rather than clamp to `FLT_MAX` or pass the value. *Rationale:* a clamp would still be a wrong, caller-invisible answer; the contract is "`CDB_OK` ⇒ valid finite result." Consistent with #79/#80. *Alternative rejected:* saturating clamp (hides the error).
- **ADR-0081-2 — `isfinite(result)` on the narrowed `float`, not on the pre-narrow `double`.** *Rationale:* the defect is the narrowing itself — a finite `double` can overflow to `Inf` only at the `(float)` cast; checking post-narrow catches both narrowing-overflow and propagated non-finite in one predicate. Matches #80 exactly.
- **ADR-0081-3 — Write-on-success-only.** `*out` mutated solely on the `CDB_OK` path (FR3/AC6). *Rationale:* prevents callers consuming stale/garbage on a signaled error; enables the sentinel-based regression assertion.
- **ADR-0081-4 — Scope lock to the 5 scalar sites.** Per-element/array writes (`out[i]`, `out[r]`, `out[r*b_cols+c]`) are explicitly out of scope (different shape, not a scalar result behind `CDB_OK`). *Rationale:* atomic, reviewable, minimal-diff change; array sites are a separate defect shape for a future audit.
- **ADR-0081-5 — Whole-file emission mandate.** `src/cdb_math.c` (~1399 LOC) emitted as a complete translation unit, changes in place, zero elision placeholders (ref the `cdb_pager.h` 302→53 gutting incident). *Rationale:* file-integrity non-behavioral gate (AC9); verified by `build` + full-file diff review.
- **ADR-0081-6 — New dedicated test file `tests/test_math_overflow.c`.** Over appending to `test_math.c`. *Rationale:* keeps the #81 red→green regression set cohesive and keyed to this audit; registered once in `tests/CMakeLists.txt` via the existing `cdb_add_test(...)` helper (consistent with `test_math_mat_det_cap_f40`, etc.).
- **ADR-0081-7 — S2 (`sqrt`) deterministic trigger = non-finite `acc`.** `sqrt` shrinks magnitude, so a finite large `acc` cannot overflow post-root; feed an already-non-finite accumulator (e.g. inputs whose squared-difference sum is `Inf`) so `!isfinite(result)` provably fires. Resolves the §8 open risk.

## 6. Test plan (deterministic, red→green replay)
One regression test per site in `tests/test_math_overflow.c`, each: write a sentinel to `*out`, invoke with an overflow/non-finite-triggering input, assert return `== CDB_E_OVERFLOW` **and** `*out` still equals the sentinel. Plus one finite-unchanged test (AC7). Mirrors `#80 test_det_overflow_signals_error` (4×4 diag `1e20f`). Registered under the `core-cpu-debug` profile (ASan+UBSan). Named tests (consistent with ideation AC `tests:` lines):
- `test_vec_dot_overflow_signals_error` (AC1, AC6, AC8)
- `test_vec_distance_overflow_signals_error` (AC2, AC6, AC8)
- `test_mat_det2_overflow_signals_error` (AC3, AC6, AC8)
- `test_mat_det3_overflow_signals_error` (AC4, AC6, AC8)
- `test_mat_trace_overflow_signals_error` (AC5, AC6, AC8)
- `test_math_overflow_sites_finite_unchanged` (AC7)

Replay oracle (AC8): against merge-base each overflow test FAILS (site returns `CDB_OK`, `*out` non-finite); against the fix each PASSES. Errored/skipped = fail.

## 7. Module manifest
Two small, disjoint-path modules. The guards land first (source invariant); the regression suite depends on them for green (authored to replay red on merge-base).

```json
{"modules": [
  {"name": "math-guards", "paths": ["src/cdb_math.c"], "purpose": "Add isfinite()+write-on-success-only guard to the 5 unguarded scalar (float) narrowing sites (cdb_math_vec_dot S1, cdb_math_vec_distance S2, cdb_math_mat_det dim==2 S3 / dim==3 S4, cdb_math_mat_trace S5), mirroring the #80 pattern; emit the full translation unit (no elision); no maths change, array/per-element sites out of scope", "depends_on": []},
  {"name": "overflow-tests", "paths": ["tests/test_math_overflow.c", "tests/CMakeLists.txt"], "purpose": "One deterministic red->green regression test per site (test_vec_dot_overflow_signals_error, test_vec_distance_overflow_signals_error, test_mat_det2_overflow_signals_error, test_mat_det3_overflow_signals_error, test_mat_trace_overflow_signals_error) asserting CDB_E_OVERFLOW + *out untouched via sentinel, plus test_math_overflow_sites_finite_unchanged (AC7); register test_math_overflow via cdb_add_test in tests/CMakeLists.txt", "depends_on": ["math-guards"]}
]}
```

## 8. Status & gates
- **Design:** complete. No new trust boundary; STRIDE residual risk = none added.
- **Tests:** specified (per-site red→green + finite-unchanged); run under `core-cpu-debug` (ASan+UBSan) per AC11.
- **Gate requests awaiting human approval:** none from me — commit/push/PR/merge are gated and stay with the coordinator. Implementation (code+tests+local ctest) is autonomous in this worktree.
- **Further-delegation needs:** none — 2 modules, both small; single engineer per slice suffices. No request for additional engineers.

**Scope guard reaffirmed:** only the 5 scalar sites; `src/cdb_math.c` whole; files touched limited to `src/cdb_math.c`, `tests/test_math_overflow.c`, `tests/CMakeLists.txt` (AC10).