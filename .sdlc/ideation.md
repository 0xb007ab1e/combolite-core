# Requirements Spec — cdb_exec.c Test-Coverage Ratchet Increment (refs #18)

## 1. Problem & business outcome
`src/cdb_exec.c` (the CMBQL streaming plan executor / cursor engine — the untrusted-wire-format query boundary) has cold error/edge/branch paths not exercised by the existing suite (`test_exec_live.c`, `test_exec_cov.c`, `test_query_matrix.c`). Untested fail-closed paths are latent regressions: a future refactor can silently break NULL-guarding, budget-exhaustion, or overflow handling without a gate going red.

**Outcome (measurable):** C **line** coverage of `src/cdb_exec.c` increases from its current #18-ratchet baseline **toward 100%**, with the new baseline locked in so it cannot regress. Success = a positive coverage delta on `src/cdb_exec.c` with zero gate regressions, not "tests were added."

## 2. Scope & non-goals
**In scope**
- One NEW test file `tests/test_cdb_exec_ratchet.c`, Unity-based, hermetic, following existing test style (mirror `test_exec_cov.c` / `test_exec_live.c` harness).
- Targeted unit tests for the remaining uncovered error/edge/branch paths of `src/cdb_exec.c`, including explicit negative/abuse-path tests.
- Exactly the `cdb_add_test(test_cdb_exec_ratchet …)` registration line added to `tests/CMakeLists.txt`.

**Non-goals (explicit)**
- **No `src/` behavior change** — unless a genuine testability/UB seam is unavoidable, in which case it MUST be called out as a labeled deviation with justification (see AC9). Cosmetic/opportunistic src edits are out.
- No edits to `tests/CMakeLists.txt` beyond the single registration line.
- No changes to other test files, other source files, the #18 ratchet threshold config, or the build/CI gate definitions.
- Not chasing coverage of files other than `src/cdb_exec.c` (incidental coverage is fine, not a target).
- No new third-party deps; no network/filesystem reliance beyond the existing hermetic fault-env harness.

## 3. Stakeholders & users
- **Consumers:** combolite-core maintainers; the #18 coverage-ratchet gate; downstream reviewers.
- **Author/owner:** john.annis@fablabfortsmith.org (requirements).
- **Sign-off:** combolite-core code reviewer (security-focused review required — this touches the untrusted query-wire boundary) + the ratchet gate verdict.

## 4. Functional requirements
- **FR1** A new hermetic Unity test file `tests/test_cdb_exec_ratchet.c` exists, registered via a single `cdb_add_test` line, building and passing under the existing warning + sanitizer flags.
- **FR2** Tests cover remaining cold **error/edge/branch** paths of `src/cdb_exec.c`, raising its line coverage above the #18 baseline.
- **FR3** Negative/abuse paths are explicitly asserted: for each NULL/negative/zero/over-budget/overflow input, call with the bad input and `ASSERT` the returned fail-closed status (e.g. `CDB_E_INVALID_ARG`, `CDB_E_NOT_FOUND`, `CDB_E_OUT_OF_BUDGET`, `CDB_E_OVERFLOW`, or NULL), never a crash/UB.
- **FR4** Tests are hermetic and deterministic: every local initialized at declaration, every pointer guarded before deref, no network/wall-clock/shared-state/real-data dependence.
- **FR5** Any unavoidable `src/` seam (testability or UB fix) is isolated, minimal, and documented inline + in the PR, referencing #18.
- **FR6** The change is traceable: references #18; the new baseline is the locked ratchet floor.

## 5. Acceptance criteria

AC1: `tests/test_cdb_exec_ratchet.c` builds and all its Unity cases pass under the project warning flags and sanitizer build (exit 0, zero leaks/UBSan/ASan findings).
    sites: tests/test_cdb_exec_ratchet.c
    tests: combolite-core:test_cdb_exec_ratchet

AC2: Line coverage of `src/cdb_exec.c` is strictly greater than the pre-change (#18 baseline) coverage, measured by the project's gcov/llvm-cov run; the ratchet floor is raised to the new value and does not regress.
    sites: tests/test_cdb_exec_ratchet.c
    tests: combolite-core:test_cdb_exec_ratchet

AC3: `cdb_exec_arena_alloc` fail-closed branches are asserted — NULL arena, NULL `arena->buf`, `align == 0`, and out-of-arena (`size > cap - aligned_used`) each return NULL; a valid request returns a zeroed, aligned pointer.
    sites: cdb_exec_arena_alloc
    tests: combolite-core:test_cdb_exec_ratchet (arena_negative_and_ok)

AC4: `cdb_exec_row_get_field` / `row_field_resolver` negative and resolution paths are asserted — any NULL of (row, eval_ctx, name, out_val, found) returns `CDB_E_INVALID_ARG`; `$id`/`$entry_id` resolve with `found=1`; an absent field yields `found=0, CDB_OK`.
    sites: cdb_exec_row_get_field, row_field_resolver
    tests: combolite-core:test_cdb_exec_ratchet (row_field_resolver_paths)

AC5: `scan_open` error path is asserted — scanning a store name absent from the catalog returns `CDB_E_NOT_FOUND` (not an empty result), and a catalog lookup error propagates.
    sites: scan_open
    tests: combolite-core:test_cdb_exec_ratchet (scan_missing_store_not_found)

AC6: Memory-budget fail-closed paths are asserted — with `mem_budget == 0` (or no allocator) growth returns NULL, and an over-budget request (`size > mem_budget - mem_used`) returns `CDB_E_OUT_OF_BUDGET` up the pin/store/carve chain, with no partial/garbage row emitted.
    sites: exec_grow, carve_buffer, pool_alloc
    tests: combolite-core:test_cdb_exec_ratchet (out_of_budget_fail_closed)

AC7: Projection overflow fail-closed is asserted — a projection whose output fields would exceed `CDB_EXEC_MAX_FIELDS` returns `CDB_E_OVERFLOW` (passthrough and computed-column paths), never a silent field drop.
    sites: project_next
    tests: combolite-core:test_cdb_exec_ratchet (project_overflow)

AC8: Previously-cold operator edge branches named in the PR (e.g. mock-scan path, `union_next` empty branch, `limit_next` offset+count exhaustion) are each driven by at least one assertion-bearing case, contributing to the AC2 delta.
    sites: scan_next, union_next, limit_next
    tests: combolite-core:test_cdb_exec_ratchet (operator_edge_branches)

AC9: Zero `src/` behavior change — `git diff` touches only `tests/test_cdb_exec_ratchet.c` and the single `cdb_add_test` line in `tests/CMakeLists.txt`; OR, if a seam was unavoidable, the `src/` diff is minimal, labeled in the PR with a justification, and is a pure testability/UB fix (no semantic change to any passing path). (Non-behavioral / process oracle: reviewer + `git diff` inspection.)

AC10: `tests/CMakeLists.txt` is modified by exactly the registration line(s) for the new test and nothing else; the PR references #18. (Non-behavioral / process oracle: diff inspection.)

AC11: Full existing gate suite (build, warnings-as-errors, sanitizers, all other tests) stays green — no regression. (Non-behavioral / process oracle: CI/local `scripts/check.sh` verdict.)

## 6. Data classification
- **Test fixtures / mock rows / synthetic stores:** `internal`, fully synthetic. No PII/PHI/cardholder/restricted data. Forbidden: any real/production data in fixtures (master §5).
- **Source under test (`src/cdb_exec.c`):** `public` (open-source engine code).
- No persistent data store, secret, or credential is created, read, or logged by these tests.

## 7. Security, privacy & compliance requirements
- **Trust boundary surfaced for threat-model attention (architect):** `cdb_exec` parses untrusted **wire-format query plans** and runs under strict step/memory budgets; the new negative/abuse tests are the proof that this boundary stays **fail-closed** (CWE-20 input validation, CWE-476 NULL deref, CWE-190 overflow, resource-exhaustion/DoS via budgets). Abuse cases to assert: NULL/truncated inputs, over-budget allocations, field-count overflow, missing-store misspelling-as-empty.
- **Fail-closed assertion rule (abuse-path mandate, master §4):** every negative test passes the bad input and asserts the returned error/NULL status — no test may assert a "happy" result on malformed input.
- **No new attack surface:** test-only code, excluded from the production library; must not weaken or bypass any existing budget/guard.
- **Compliance:** none triggered (no personal/regulated data). SSDLC gates (coverage ratchet, sanitizers, security review of the boundary) apply.

## 8. Assumptions, risks & open questions
- **Assumption (A1):** the #18 ratchet measures **line** coverage per-file and will accept a raised floor for `src/cdb_exec.c`. *Needs confirmation before design if the gate is directory-aggregate rather than per-file.*
- **Assumption (A2):** the existing fault-env / mock-scan harness (`cdb_exec_set_mock_scan`, `cdb_faultenv`) is sufficient to reach the targeted branches without a live DB for most cases.
- **Risk (R1, low):** some residual branches may be unreachable without a `src/` seam. Mitigation: AC9 permits a justified minimal seam; if a branch is genuinely dead code, flag it as an open question rather than forcing coverage.
- **Risk (R2, med):** chasing 100% tempts brittle white-box tests coupled to implementation. Mitigation: assert observable status/outputs (behavior), not internal state.
- **Open question (Q1 — decide before "done"):** exact numeric coverage target/floor for AC2 — "toward 100%" increment vs a specific percentage. Owner: ratchet gate config (#18).
- **Open question (Q2):** are any currently-cold branches provably unreachable (dead)? If so, resolution is a documented justification, not a test. Owner: architect/engineer during design.