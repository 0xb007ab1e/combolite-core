Everything confirmed. Key finding: the #18 ratchet gate (`.jev/coverage.toml`) is **repo-aggregate** `line_min=50`, **not per-file** — correcting spec assumption A1. Design below.

---

# Design — `cdb_exec.c` Coverage-Ratchet Increment (refs #18)

## 1. Context & shape of the work

Brownfield, test-only. Deliverable is **one new hermetic Unity test file** (`tests/test_cdb_exec_ratchet.c`) plus **one** `cdb_add_test` registration line. No production code changes expected (AC9 zero-diff is the default; a minimal testability/UB seam is permitted only if a branch is genuinely unreachable, and must be labeled). This is a single atomic engineer slice — a single `.c` translation unit cannot be split across parallel engineers without violating parallel-edit atomicity (master §1), so the manifest is deliberately **one module**.

## 2. Components & interfaces

The System-Under-Test is `src/cdb_exec.c`, reached through two seams already exported in `src/cdb_exec.h`:

| Seam | Interface | Reaches (sites) |
|---|---|---|
| **Direct API** | `cdb_exec_arena_alloc(arena,size,align)` | `cdb_exec_arena_alloc`, `align_up` (AC3) |
| **Direct API** | `cdb_exec_row_get_field(row,eval_ctx,name,len,out,found)` | `cdb_exec_row_get_field`, `row_field_resolver` (AC4) |
| **Cursor API** | `cdb_exec_open` → `cdb_exec_next` → `cdb_exec_close` over wire-format plans built with `cdb_query_write_*` | `scan_open`, `scan_next`, `project_next`, `union_next`, `limit_next`, `exec_grow`, `carve_buffer`, `pool_alloc` (AC5–AC8) — all `static`, driven behaviorally |
| **Mock seam** | `cdb_exec_set_mock_scan(cur,name,len,rows,n)` | `scan_next` mock path (AC8) |

The `static` operator functions are **not** linked directly; they are exercised through the public cursor by shaping the query plan and the cursor's budget (`mem_budget`) / scratch size so control flow lands on the target branch. This keeps tests behavior-coupled (status/outputs), not white-box (mitigates R2).

Test harness mirrors `test_exec_cov.c`: static `cdb_faultenv`/`cdb_env`/`cdb_db` + statically-sized arenas (`setUp`/`tearDown`), `cdb_query_writer` helpers, `q_begin`/`q_open`/`drain_rows`. No network, no wall-clock, no shared mutable state (FR4).

## 3. Data flow

```
wire-format query plan (untrusted) ──► cdb_exec_open ──► operator tree (vtab open/next)
                                                               │
budget: mem_budget / scratch arena ────────────────────────────┤  ← fail-closed decision points
                                                               ▼
                             cdb_exec_next ──► cdb_exec_row  OR  cdb_status error (CDB_E_*)
```
Each negative test drives a bad input (NULL / missing store / over-budget / over-`CDB_EXEC_MAX_FIELDS`) and **asserts the returned fail-closed status**, never a crash and never a happy result on malformed input (FR3, §7 abuse mandate).

## 4. Trust boundary — STRIDE (SUT: untrusted wire-format query boundary under budget)

| STRIDE | Threat at the boundary | The test that proves fail-closed |
|---|---|---|
| **S**poofing | Misspelt store name read as "no rows" (silent wrong answer) | AC5 `scan_missing_store_not_found` → `CDB_E_NOT_FOUND` |
| **T**ampering | Truncated/NULL inputs mutate state or deref NULL (CWE-476) | AC3/AC4 NULL-guards → NULL / `CDB_E_INVALID_ARG` |
| **R**epudiation | n/a (no persistent writes; tests are read-only on synthetic stores) | — |
| **I**nfo disclosure | Over-cap projection drops fields silently (truncated = wrong) | AC7 `project_overflow` → `CDB_E_OVERFLOW` |
| **D**enial of service | Unbounded buffering / allocation past budget (CWE-400) | AC6 `out_of_budget_fail_closed` → `CDB_E_OUT_OF_BUDGET`, no partial row |
| **E**levation | Integer/overflow in sizing → OOB (CWE-190) | AC6 budget arithmetic + AC7 field-count cap under sanitizers |

Abuse paths are the **proof** that the boundary stays fail-closed; sanitizer-clean (ASan/UBSan/LSan) execution is the oracle that no NULL/overflow path is UB (AC1).

## 5. Test-case map (keep names consistent with AC `tests:` sub-lines)

| AC | Unity case | Asserts |
|---|---|---|
| AC3 | `test_arena_negative_and_ok` | NULL arena / NULL `buf` / `align==0` / `size > cap-aligned_used` → NULL; valid → zeroed aligned ptr |
| AC4 | `test_row_field_resolver_paths` | each NULL arg → `CDB_E_INVALID_ARG`; `$id`/`$entry_id` → found=1; explicit field → found=1; absent → found=0, `CDB_OK` |
| AC5 | `test_scan_missing_store_not_found` | unknown store at open → `CDB_E_NOT_FOUND` (not empty) |
| AC6 | `test_out_of_budget_fail_closed` | Sort/buffer under `mem_budget==0` + tiny scratch → `CDB_E_OUT_OF_BUDGET` up the pin/carve/pool chain, no row emitted |
| AC7 | `test_project_overflow` | projection exceeding `CDB_EXEC_MAX_FIELDS` (passthrough + computed paths) → `CDB_E_OVERFLOW` |
| AC8 | `test_operator_edge_branches` | mock-scan path (`cdb_exec_set_mock_scan`); `union_next` empty-branch advance; `limit_next` offset+count exhaustion |

Every local initialized at declaration; every pointer guarded before deref (gate-friction avoidance, FR4).

## 6. Key ADR decisions

- **ADR-1 — Drive `static` operators through the public cursor, not symbol-exposure.** Keep AC9 zero src-diff; assert observable status/outputs (behavior) → refactor-robust (R2). No new exported symbols.
- **ADR-2 — Default to zero `src/` change; a seam is a last resort.** If a residual branch (e.g. `row_field_resolver` NULL-guard, or a catalog `get_store` error propagation in `scan_open`) proves unreachable via public seams, prefer flagging it as dead/defensive (Q2 resolution = documented justification) over forcing a src seam. Any unavoidable seam is minimal, inline-commented, PR-labeled, references #18 (FR5/AC9).
- **ADR-3 — Resolve A1: the #18 gate is repo-aggregate, not per-file.** `.jev/coverage.toml` is a single `line_min=50` over combolite-core (currently ~54%). The increment raises **aggregate** coverage and cannot regress it; AC2's per-file delta is evidence measured by the gcov/llvm-cov run, **not** a config edit. The threshold config is **not** touched (non-goal). Q1 "specific %" is therefore moot — success is a positive measured per-file delta on `src/cdb_exec.c` with the aggregate floor held.
- **ADR-4 — Single translation unit = single atomic slice.** No sub-file parallelism (master §1 atomicity); exactly one `cdb_add_test` line; no edits to other tests/sources/config (AC10).
- **ADR-5 — Hermetic static-arena harness, mirror `test_exec_cov.c`.** Reuse `combolite_testing` fault-env; synthetic `internal`-class fixtures only; no real/prod data (§6, master §5).

## 7. Gate & status

- Autonomous (this phase): design only. No code written, no commit/push.
- Verification gates that will apply at implement/done: build + warnings-as-errors + ASan/UBSan/LSan (AC1), full existing suite green (AC11), measured gcov delta on `src/cdb_exec.c` (AC2), `git diff` scope check (AC9/AC10).
- **Gate requests awaiting human approval:** none yet (commit/push/PR are gated and deferred to the coordinator per `workflow-gated-actions`).
- **Further delegation:** none — single-engineer slice.

---

## MODULE MANIFEST

```json
{"modules": [
  {"name": "test_cdb_exec_ratchet", "paths": ["tests/test_cdb_exec_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity test file covering cold error/edge/branch paths of src/cdb_exec.c (arena NULL/align/out-of-arena fail-closed AC3; row_field_resolver/cdb_exec_row_get_field NULL + $id/$entry_id + absent-field resolution AC4; scan_open missing-store CDB_E_NOT_FOUND AC5; exec_grow/carve_buffer/pool_alloc out-of-budget CDB_E_OUT_OF_BUDGET AC6; project_next CDB_EXEC_MAX_FIELDS overflow CDB_E_OVERFLOW AC7; scan_next mock path + union_next empty-branch + limit_next offset/count exhaustion AC8), driven behaviorally through the public cdb_exec_open/next cursor and cdb_exec_arena_alloc/cdb_exec_row_get_field/cdb_exec_set_mock_scan seams; harness mirrors tests/test_exec_cov.c; plus the single cdb_add_test(test_cdb_exec_ratchet) registration line. No src/ behavior change (AC9); references #18.", "depends_on": []}
]}
```