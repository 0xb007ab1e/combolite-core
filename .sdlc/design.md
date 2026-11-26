## Design — `cdb_ts.c` coverage ratchet (test-only, ref #18)

### Verdict on scope
Test-only brownfield increment. **One** new file `tests/test_cdb_ts_ratchet.c` + **one** `cdb_add_test` line. No `src/` change expected (AC4 diff-empty `src/`). All 16 ACs are reachable through public entry points — confirmed the referenced sites are real static inner impls (`ts_get` L143, `series_key` L315, `check_def` L763, `ts_create_in` L239, `ts_series_in` L819, `ts_list_in` L913, `ts_append_in` L1043, `ts_range_in` L1974, `ts_set/get/apply_retention_in`, `ts_drop_before_in` L1156, `ts_downsample_run_in` L2387, `flush_downsample_bucket` L2251, `cdb_ts_nib_moved` L1352). **Site names in the ideation match the source verbatim — no fix needed.**

### Components / interfaces (reused, not built)
- **Harness** — mirror `tests/test_ts_cov.c`: `cdb_faultenv` in-memory arena, static `cfg`/`db`, `setUp`/`tearDown`, `open_db()`, `begin()`/`commit()`, `make()`/`enc_point()`/`def4()`/`defN()`/`series_of()`/`append1()`/`read_all()`. Public API surface under test: `cdb_ts_{create,series,list,append,range,set/get/apply_retention,drop_before,downsample_run,nib_moved}` from `src/cdb_ts.h` + `include/combolite/cdb_ts.h`.
- **Deliverable** — Unity test functions (one per AC5–AC16) registered in `main()` via `RUN_TEST`, the file registered via `cdb_add_test(test_cdb_ts_ratchet)`.

### Data flow
Synthetic in-arena fault-env → `cdb_db` → TS public call → assert typed `cdb_status` + out-params. No I/O, no clock, no shared mutable state across tests (`setUp` re-inits env each test). Fail-closed contract: every NULL/negative/oversized input asserts the returned status (FR4), never "did not crash."

### Trust boundaries (STRIDE) — relevant slices only
- **Caller→TS API (untrusted args):** **T**ampering/**E**levation via malformed def/series-key/spec → mitigated by asserting arg-rejection paths (`CDB_E_INVALID_ARG`/`OVERFLOW`/`STATE`). This increment *proves* those guards fire.
- **Audit-store boundary (**E**levation/**R**epudiation):** AC13 asserts `CDB_E_SECURITY` on `drop_before`/`set_retention`/`apply_retention`/`downsample` vs `CDB_AUDIT_STORE_ID` — preserves audit-completeness guard (OWASP A01/A09; #37/#54).
- **On-disk record decoder (**T**ampering, untrusted bytes):** `decode_create`/`next_point`/`point_of`/`rec_get`/`blk_decode`. **Out of scope** here beyond incidental branch coverage — corrupt-record *fuzzing* stays a separate adversarial backlog item (ideation §7). **Decision (RISK in §8): do NOT craft corrupt-record fixtures;** `CDB_E_CORRUPT`-from-damaged-record lines that need a crafted-corrupt seam are documented as unreachable-without-seam rather than forced (respects AC4). `cdb_ts_nib_moved` `oklen!=16`→`CDB_E_CORRUPT` IS reachable via the public arg (AC15) and is covered.

### ADRs
- **ADR-1 — Single test file, single `cdb_add_test` line.** Honors ideation hard constraint + parallel-edit atomicity (master §1): the whole deliverable is one file, so exactly one engineer slice. No splitting functions across agents.
- **ADR-2 — No `src/` seam.** Target "toward 100%," not "100%." Lines unreachable from the public API without a testability/UB seam are documented in the PR, not forced — keeps `src/` diff-empty (AC4). A seam would be a separate reviewed decision.
- **ADR-3 — Mirror `test_ts_cov.c` style, don't refactor it.** No edits to existing tests (non-goal). Duplication of harness statics is accepted (AHA over wrong abstraction) to keep the slice hermetic and the diff additive-only.
- **ADR-4 — Baseline measured on-worktree.** AC3 is "strictly greater," not a fixed number; engineer captures llvm-cov baseline before/after per `docs/dev/testing-and-coverage.md`. Ratchet non-regression asserted whole-repo (conservative read of #18; confirm gate semantics at verification).
- **ADR-5 — Function↔AC 1:1 mapping.** Each Unity function name equals the ideation `tests:` sub-line (e.g. `test_append_arg_and_missing`) so named-site traceability for the behavioral gate lines up.

### Engineer guidance (gate-friction avoidance, FR6)
Init every local at declaration; guard every pointer before deref; for NULL/negative paths pass the bad input and `TEST_ASSERT_EQUAL_INT(expected_status, call(...))`. Reuse `CDB_TS_*` enums/consts. Keep blocks small so the pager arena stays bounded (as `test_ts_cov.c` does). Run serially if `test_coord` flakes under `-jN` (unrelated).

### Module manifest

```json
{"modules": [
  {"name": "ts_ratchet_tests", "paths": ["tests/test_cdb_ts_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New Unity coverage-ratchet test file for src/cdb_ts.c plus its single cdb_add_test(test_cdb_ts_ratchet) registration line. Mirrors tests/test_ts_cov.c harness (cdb_faultenv in-memory arena, open_db/begin/commit/make/enc_point/series_of/append1/read_all). One test function per AC5-AC16, each asserting the typed cdb_status on error/edge/branch and negative/abuse paths: test_append_arg_and_missing (AC5 -> ts_append_in), test_append_late_and_clock (AC6 -> ts_append_in), test_create_arg_dup_state (AC7 -> ts_create_in), test_series_key_rejects (AC8 -> series_key/ts_series_in), test_check_def_rejects (AC9 -> check_def), test_list_args_and_paging (AC10 -> ts_list_in), test_range_edges (AC11 -> ts_range_in), test_retention_roundtrip (AC12 -> ts_set/get/apply_retention_in), test_audit_store_guarded (AC13 -> ts_drop_before_in/ts_set_retention_in/ts_apply_retention_in/ts_downsample_run_in, asserts CDB_E_SECURITY), test_downsample_args_and_aggs (AC14 -> ts_downsample_run_in/flush_downsample_bucket, COUNT/SUM/MIN/MAX/AVG/FIRST/LAST + non-numeric CDB_E_UNSUPPORTED), test_nib_moved_rejects (AC15 -> cdb_ts_nib_moved, oklen!=16 CDB_E_CORRUPT + unknown CDB_E_NOT_FOUND), test_ts_get_unsupported_invalid (AC16 -> ts_get). No src/ edits; tests/CMakeLists.txt changed only by the added cdb_add_test line. Hermetic, every local initialized at declaration, every pointer guarded before deref.", "depends_on": []}
]}
```

Single module by design (ADR-1): the deliverable is one file plus one build-registration line, so it is one engineer slice with disjoint ownership — no parallel-edit contention.

### Returned summary
- **Built (paths):** design only; implementation is `tests/test_cdb_ts_ratchet.c` + 1 line in `tests/CMakeLists.txt`.
- **Decisions/ADRs:** ADR-1…5 above; key call: **no `src/` seam, no corrupt-record fixtures** — residual unreachable lines documented, not forced.
- **Test status:** n/a (design phase). Gate target: clean strict-warning build, full CTest green, `src/cdb_ts.c` line coverage strictly > baseline, ratchet no per-file regression.
- **Gate requests awaiting human approval:** none (autonomous design). Commit/push/PR remain gated — not performed.
- **Further-delegation needs:** none — one engineer slice suffices.