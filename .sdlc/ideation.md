# Requirements Spec — combolite-core TEST-COVERAGE ratchet: `src/cdb_ts.c` (ref #18)

## 1. Problem & business outcome
`src/cdb_ts.c` (time-series storage: create/append/range/retention/downsample/apply) has residual uncovered error, edge, and branch paths. Untested branches = latent regressions that the coverage ratchet (#18) is meant to prevent. Add targeted Unity unit tests that drive those paths, raising measured **C line coverage of `src/cdb_ts.c` toward 100%**, with no behavior change.

**Success metric:** line coverage of `src/cdb_ts.c` (Clang source-based, per `docs/dev/testing-and-coverage.md`) strictly increases vs. the pre-change baseline on this worktree, and the ratchet gate does not regress any other file. No `src/` behavior change (diff-empty `src/`), unless a called-out testability/UB seam.

## 2. Scope & non-goals
**In scope**
- One NEW test file (`tests/test_cdb_ts_ratchet.c`), registered via a single added `cdb_add_test(...)` line.
- Hermetic unit tests exercising remaining error/edge/branch paths of `src/cdb_ts.c`, including explicit negative / abuse-path assertions.

**Non-goals (explicitly out)**
- NO `src/` behavior change. (A genuine testability/UB seam is the only exception, and must be called out in the PR with justification — treat as a separate, reviewable decision.)
- NO edits to `tests/CMakeLists.txt` beyond the new `cdb_add_test` line(s).
- NO edits to existing test files, specs, or build presets.
- NOT chasing 100% if the residual lines are unreachable without a seam — document them instead.
- NO new coverage of other `src/` files as a goal (incidental coverage is fine).
- NO performance, API, or schema work.

## 3. Stakeholders & users
- **Consumer:** combolite-core maintainers; the coverage-ratchet CI gate (#18).
- **Author/owner:** this delegated PM (requirements); engineer implements; reviewer approves.
- **Sign-off:** maintainer review + green gates (ratchet non-regression, full suite pass).

## 4. Functional requirements
- **FR1 — New registered test file.** Add `tests/test_cdb_ts_ratchet.c`, registered with exactly one new `cdb_add_test` line; it builds under the strict warning set and runs under CTest as `combolite-core:test_cdb_ts_ratchet`.
- **FR2 — Coverage increase.** The new tests raise measured line coverage of `src/cdb_ts.c` over the baseline; the ratchet gate reports no per-file regression anywhere.
- **FR3 — Error/edge/branch paths.** Cover the thin paths, at minimum: `ts_get`/create guards (`CDB_E_UNSUPPORTED`, non-TS store `CDB_E_INVALID_ARG`, dropped `CDB_E_NOT_FOUND`, `CDB_E_STATE`, duplicate `CDB_E_EXISTS`); `series_key`/`check_def` argument rejections and `CDB_E_OVERFLOW`; `cdb_ts_append` (`n==0` no-op, NULL points, missing series, late reject/within `CDB_E_STATE`, payload `CDB_E_OVERFLOW`, no-clock `CDB_E_UNSUPPORTED`); `cdb_ts_list` arg/cursor validation + pagination resume + buffer-too-small; `cdb_ts_range` empty/partial/too-small/not-found; retention set/get/apply; `cdb_ts_downsample_run` arg/bucket validation and every aggregation incl. non-numeric `CDB_E_UNSUPPORTED` and capture `CDB_E_OVERFLOW`; `cdb_ts_nib_moved` bad-key/not-found.
- **FR4 — Negative / abuse-path assertions.** For every NULL/negative/malformed input path, pass the bad input and ASSERT the returned status (never just "did not crash").
- **FR5 — Security-path preservation.** Assert the audit-store guards still return `CDB_E_SECURITY` on `drop_before`/`set_retention`/`apply_retention`/`downsample` against `CDB_AUDIT_STORE_ID` (and the configured audit store).
- **FR6 — Hermetic & style-conformant.** Use the existing in-memory fault-env harness and conventions of `tests/test_ts_cov.c`; no network, no wall-clock, no shared mutable global leakage across tests; every local initialized at declaration; every pointer guarded before deref.

## 5. Acceptance criteria
AC1: `tests/test_cdb_ts_ratchet.c` exists and is registered by exactly one added `cdb_add_test` line in `tests/CMakeLists.txt`; `git diff` shows `tests/CMakeLists.txt` changed only by added `cdb_add_test` line(s).
    sites: tests/CMakeLists.txt, tests/test_cdb_ts_ratchet.c
    tests: combolite-core:test_cdb_ts_ratchet
AC2: the debug build compiles `test_cdb_ts_ratchet` clean under the strict warning set and the full CTest suite passes (no new failures/flakes).
    sites: tests/test_cdb_ts_ratchet.c
    tests: combolite-core:test_cdb_ts_ratchet
AC3: measured line coverage of `src/cdb_ts.c` is strictly greater than the pre-change baseline (llvm-cov report per `docs/dev/testing-and-coverage.md`), and the ratchet gate reports no per-file coverage regression.
    sites: tests/test_cdb_ts_ratchet.c
    tests: combolite-core:test_cdb_ts_ratchet
AC4: `git diff` touches no file under `src/`. If a testability/UB seam is unavoidable, the `src/` diff is minimal, called out in the PR body with justification, and behavior-preserving (full suite still green).
    sites: src/cdb_ts.c
    tests: combolite-core:test_cdb_ts_ratchet
AC5: `cdb_ts_append` with `points==NULL` (n>0) returns `CDB_E_INVALID_ARG`; with `n==0` returns `CDB_OK`; to a missing series returns `CDB_E_NOT_FOUND` — each asserted on the returned status.
    sites: ts_append_in
    tests: test_cdb_ts_ratchet.c::test_append_arg_and_missing
AC6: a late point under `CDB_TS_LATE_REJECT` (and one beyond `lateness` under `CDB_TS_LATE_WITHIN`) returns `CDB_E_STATE`; a `use_clock` append with no clock configured returns `CDB_E_UNSUPPORTED`.
    sites: ts_append_in
    tests: test_cdb_ts_ratchet.c::test_append_late_and_clock
AC7: `cdb_ts_create` with `late_mode > CDB_TS_LATE_HOLD` or `lateness < 0` returns `CDB_E_INVALID_ARG`; a duplicate name returns `CDB_E_EXISTS`; a call while `in_tx`/failed returns `CDB_E_STATE`.
    sites: ts_create_in
    tests: test_cdb_ts_ratchet.c::test_create_arg_dup_state
AC8: `cdb_ts_series`/`series_key` rejects NULL name, zero len, `ntags > CDB_TS_MAX_TAGS`, NULL tags with ntags>0, duplicate tag key, and NULL tag key/value with `CDB_E_INVALID_ARG`; an over-long key yields `CDB_E_OVERFLOW`.
    sites: series_key, ts_series_in
    tests: test_cdb_ts_ratchet.c::test_series_key_rejects
AC9: `check_def` rejects bad precision, negative window, zero fields, too many fields, unknown field type, and non-increasing field IDs with `CDB_E_INVALID_ARG`.
    sites: check_def
    tests: test_cdb_ts_ratchet.c::test_check_def_rejects
AC10: `cdb_ts_list` returns `CDB_E_INVALID_ARG` for NULL `cursor`/`cursor_len`/`ents`/`buf`/`n` and for `*cursor_len > cursor_cap`; a multi-batch enumeration resumes correctly across the continuation token; an undersized `buf`/`cursor_cap` yields `CDB_E_BUFFER_TOO_SMALL`.
    sites: ts_list_in
    tests: test_cdb_ts_ratchet.c::test_list_args_and_paging
AC11: `cdb_ts_range` with `from >= to` or no points returns `CDB_OK` with `*n==0`; a missing series returns `CDB_E_NOT_FOUND`; a buffer too small for even one row returns `CDB_E_BUFFER_TOO_SMALL`; a partial fill sets `*next` to the first unreturned timestamp.
    sites: ts_range_in
    tests: test_cdb_ts_ratchet.c::test_range_edges
AC12: `cdb_ts_set_retention` rejects `max_age_ticks < 0` with `CDB_E_INVALID_ARG` and a missing series with `CDB_E_NOT_FOUND`; `cdb_ts_get_retention` with NULL out returns `CDB_E_INVALID_ARG`; set-then-get round-trips; setting 0 clears; `cdb_ts_apply_retention` is a no-op (returns `CDB_OK`) when retention is unset.
    sites: ts_set_retention_in, ts_get_retention_in, ts_apply_retention_in
    tests: test_cdb_ts_ratchet.c::test_retention_roundtrip
AC13: audit-store guards: `drop_before`, `set_retention`, `apply_retention`, and `downsample_run` against `CDB_AUDIT_STORE_ID` (and a configured audit store) each return `CDB_E_SECURITY`.
    sites: ts_drop_before_in, ts_set_retention_in, ts_apply_retention_in, ts_downsample_run_in
    tests: test_cdb_ts_ratchet.c::test_audit_store_guarded
AC14: `cdb_ts_downsample_run` returns `CDB_E_INVALID_ARG` for NULL `db`/`spec`/`points_generated`, `bucket_step <= 0`, or `from_ts >= to_ts`; a non-numeric field under a numeric aggregation returns `CDB_E_UNSUPPORTED`; COUNT/SUM/MIN/MAX/AVG/FIRST/LAST each produce the expected bucket output.
    sites: ts_downsample_run_in, flush_downsample_bucket
    tests: test_cdb_ts_ratchet.c::test_downsample_args_and_aggs
AC15: `cdb_ts_nib_moved` with `oklen != 16` returns `CDB_E_CORRUPT`; for an unknown store/block/address it returns `CDB_E_NOT_FOUND`.
    sites: cdb_ts_nib_moved
    tests: test_cdb_ts_ratchet.c::test_nib_moved_rejects
AC16: `ts_get` unsupported/invalid paths are exercised — missing TS buffers/work (or undersized `ts_work`) yields `CDB_E_UNSUPPORTED`; a non-time-series store yields `CDB_E_INVALID_ARG`; a dropped store yields `CDB_E_NOT_FOUND` — asserted via a public entry point that reaches `ts_get`.
    sites: ts_get
    tests: test_cdb_ts_ratchet.c::test_ts_get_unsupported_invalid

## 6. Data classification
- **Source + test code:** internal.
- **Test fixtures/data:** synthetic, in-memory (fault-env arena) — public/internal; no real data.
- **No PII / PHI / cardholder / restricted data** is touched. (`cdb_ts.c` stores arbitrary caller values in production, but this task introduces only synthetic test inputs — master §5: no production data in tests.)
- No secrets, keys, or credentials in tests or fixtures.

## 7. Security, privacy & compliance requirements
- **Preserve, don't weaken, the audit-store security guard** (`CDB_E_SECURITY`) — AC13 asserts it; a test that only confirms success paths would let a regression through (OWASP A01/A09 adjacency; audit-completeness gap #37/#54 context).
- **Abuse-path tests are mandatory** (master §4, FR4): malformed/NULL/negative/oversized inputs assert the returned typed status (fail-closed contract), never just non-crash.
- **No behavior change** means no new attack surface; `src/` stays diff-empty (AC4). A testability seam, if ever needed, is a reviewed exception, not a default.
- **Hermetic & deterministic** (master §4): no network, no wall-clock, no shared mutable state across tests; reproducible under `ctest`.
- **Trust boundary to flag for design (not modeled here):** `cdb_ts.c` parses untrusted on-disk records and client value payloads (`decode_create`, `next_point`, `point_of`, `rec_get`, `blk_decode`). This increment improves branch coverage of those decoders but is **not** a substitute for the standing adversarial/fuzz requirement — note for the architect that corrupt-record fuzzing of these decoders remains a separate backlog item.

## 8. Assumptions, risks & open questions
- **ASSUMPTION:** `tests/test_ts_cov.c` fixture/harness is the sanctioned style to mirror; new file reuses that in-memory fault-env setup. (verified: file read.)
- **ASSUMPTION:** named `sites` are the true implementing sites; the behavioral gate treats the NEW test file as the diff-bearing artifact and `combolite-core:test_cdb_ts_ratchet` as the proving test — engineer refines Unity function names to final.
- **RISK:** some residual lines (e.g. `CDB_E_CORRUPT` from a damaged on-disk record, or writer-overflow interior branches) may be unreachable from the public API without a seam or crafted-corrupt fixture → if so, document as unreachable-without-seam rather than forcing a `src/` change (respects AC4). **Decide before design:** is crafting a corrupt-record fixture (read-only, via the index/pager test helpers) acceptable, or are those lines deferred to the fuzz backlog?
- **RISK:** `test_coord` flakiness under high `-jN` (per docs) — unrelated to this file; run serially if it spuriously fails; not a gate on this change.
- **OPEN QUESTION:** exact pre-change coverage baseline number for `src/cdb_ts.c` — engineer measures on this worktree before/after; AC3 is "strictly greater," not a fixed target, so no decision blocked.
- **OPEN QUESTION:** does the ratchet gate (#18) assert whole-repo non-regression or only the touched file? Spec requires no per-file regression anywhere (conservative); confirm gate semantics at verification.