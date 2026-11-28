No code edits required this revision. Verified the existing worktree changes already correctly address #81, and the reported failing check was a transient flake, not caused by this change.

## Summary

**Edits made this revision: none.** The worktree already contains the complete, correct #81 implementation; nothing in scope needs changing.

**CWE-787 judge flag (score 0.45, below 0.55 block threshold) — not actionable, no fix:**
The diff introduces only guarded *scalar* writes `*out = result;` to a caller-supplied single `float*` — no `strcpy/memcpy`, no array/index write, no buffer. Per the #81 scope guard I did not touch any per-element/array write (`out[i] = …`). No out-of-bounds write surface was introduced, so there is nothing to bound-check beyond what the finiteness guard already gates.

**Failing check `test_coord` (#13) — environmental timing flake, now green:**
- `test_coord` has zero dependency on `cdb_math.c` (it exercises coordinator liveness via real wall-clock `h.ops->sleep` + a 50 ms beat / 150 ms dead-timeout responder on real host directories/flock). It flakes under heavy parallel ASan load.
- Ran it in isolation 3/3 → PASS.
- Ran the **full `core-cpu-debug` suite (ASan+UBSan)** as the gate does: **100% tests passed, 0 failed out of 156** (exit 0), including `test_coord` (#13) and the new `test_math_overflow`.
- Touching it is forbidden by the #81 scope guard (`ONLY src/cdb_math.c`); it is not part of this defect.

**#81 implementation re-verified in place:**
- `src/cdb_math.c` — whole (1447 lines, complete TU, no elision/fragment), `<math.h>` included. All 5 target scalar sites now compute `float result = (float)<expr>; if (!isfinite(result)) return CDB_E_OVERFLOW; *out = result; return CDB_OK;` (vec_dot, vec_distance, mat_det dim==2, mat_det dim==3, mat_trace). `grep '\*out = (float)'` → zero unguarded scalar sites remain; 6 `isfinite` guards total (5 new + #80's dim≥4 path). Maths unchanged; `*out` written on success only; zero determinant stays finite→`CDB_OK`.
- `tests/test_math_overflow.c` — 6 tests PASS: one red→green regression per site (overflow/non-finite → `CDB_E_OVERFLOW` with `*out` sentinel untouched) + a finite-result continuity test (incl. legit-zero 3×3 det stays `CDB_OK`).
- `tests/CMakeLists.txt` — `cdb_add_test(test_math_overflow)` registered under `combolite-core`.

Fail-closed behavior confirmed: an unrepresentable result signals `CDB_E_OVERFLOW`, never a silent `Inf/NaN` behind `CDB_OK`; finite-result behavior unchanged. Refs #79/#80, closes #81.