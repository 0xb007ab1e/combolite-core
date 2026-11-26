# Requirements Spec — cdb_hostfile.c Coverage Ratchet (brownfield, #18)

## 1. Problem & business outcome
`src/cdb_hostfile.c` (POSIX host-file storage backend) has uncovered error/edge/branch paths under the combolite-core coverage ratchet (#18). Untested error paths in the durability substrate are latent crash-safety risk. **Outcome:** raise Clang source-based **line coverage of `src/cdb_hostfile.c` toward 100%** (and lift its branch coverage), moving the #18 per-file ratchet floor up and keeping the gate green — without changing shipped behavior.

Success metric: measured line coverage of `src/cdb_hostfile.c` ≥ the new ratchet target (toward 100%); every previously-uncovered reachable-without-a-seam branch enumerated in FR1 exercised; zero net production-behavior change; full suite + coverage gate green.

## 2. Scope & non-goals
**In scope:** a new hermetic Unity test file `tests/test_cdb_hostfile_ratchet.c` targeting the uncovered paths of `cdb_hostfile.c`; registration via a single `cdb_add_test(...)` line.
**Non-goals / out of scope:**
- Any change to `src/cdb_hostfile.c` behavior — **unless** a genuine testability/UB seam is unavoidable, which must be surfaced (AC9) and is otherwise deferred.
- Editing `tests/CMakeLists.txt` beyond the one new `cdb_add_test` line.
- Touching other test files, other `src/**`, public headers, or the ratchet floor config by hand.
- Covering EINTR retry loops that are **unreachable hermetically without a src seam** (see OQ1) — explicitly deferred, not failed.
- Coverage of other translation units.

## 3. Stakeholders & users
Consumers: combolite-core maintainers; the #18 coverage ratchet gate; CI. **Sign-off:** repo owner (johnannis) / core maintainer via PR review referencing #18. Downstream: architect + engineer who refine site/test names.

## 4. Functional requirements
- **FR1 — Cover reachable error/edge/branch paths** of `cdb_hostfile.c` not already exercised by `tests/test_hostfile.c`: offset-overflow rejection (`hf_offset_ok` false) on read/program/truncate; `hf_errno_status` non-ENOENT (EIO) branch; read `n<0`→`CDB_E_IO`; readonly rejection on `hf_erase`/`hf_truncate` and the readonly early-return in `hf_sync`; I/O failure in `hf_size` (fstat fail) and other ops via an invalidated fd; `hf_close` idempotent double-close (fd<0 branch); `cdb_hostfile_open` NULL-arg rejection, EXCL-without-CREATE rejection, and EXCL create-then-exists→`CDB_E_EXISTS`.
- **FR2 — Explicit negative/abuse-path tests:** NULL pointers and invalid/overflowing offsets passed in; assert the returned typed status (never deref-then-crash).
- **FR3 — Hermetic & style-consistent:** no network, no wall-clock, no shared mutable state beyond per-test temp file; uses `CDB_TEST_TMPDIR`, `setUp`/`tearDown` unlink pattern, Unity asserts — matching `tests/test_hostfile.c`.
- **FR4 — Registration:** new file registered via exactly one new `cdb_add_test(test_cdb_hostfile_ratchet)` line; builds clean under the strict warning set.
- **FR5 — Gate-friction hygiene:** every local initialized at declaration; every pointer guarded before deref; NULL/negative paths pass NULL/invalid then ASSERT the returned status.
- **FR6 — No behavior change** to `src/cdb_hostfile.c` (or any `src/**`); if a seam is truly required it is called out per AC9 and gated separately.

## 5. Acceptance criteria
AC1: Reading/programming/truncating at an offset where `hf_offset_ok` is false returns `CDB_E_INVALID_ARG` (overflow-rejection branch exercised).
    sites: tests/test_cdb_hostfile_ratchet.c::test_offset_overflow_rejected
    tests: tests/test_cdb_hostfile_ratchet.c::test_offset_overflow_rejected
AC2: An I/O operation (`read`/`program`/`sync`/`size`/`truncate`) on a handle whose underlying fd has been invalidated returns `CDB_E_IO` (and `hf_size` fstat-fail + non-ENOENT `hf_errno_status` branch exercised), with no crash.
    sites: tests/test_cdb_hostfile_ratchet.c::test_io_error_on_invalid_fd
    tests: tests/test_cdb_hostfile_ratchet.c::test_io_error_on_invalid_fd
AC3: On a READONLY handle, `cdb_storage_erase` and `cdb_storage_truncate` return `CDB_E_READ_ONLY`, and `cdb_storage_sync` returns `CDB_OK` via the readonly early-return.
    sites: tests/test_cdb_hostfile_ratchet.c::test_readonly_mutators_rejected
    tests: tests/test_cdb_hostfile_ratchet.c::test_readonly_mutators_rejected
AC4: `cdb_hostfile_open` returns `CDB_E_INVALID_ARG` when `hf`, `path`, or `out` is NULL (each asserted), passing NULL explicitly.
    sites: tests/test_cdb_hostfile_ratchet.c::test_open_null_args_rejected
    tests: tests/test_cdb_hostfile_ratchet.c::test_open_null_args_rejected
AC5: `cdb_hostfile_open` with `CDB_HOSTFILE_EXCL` but no `CDB_HOSTFILE_CREATE` returns `CDB_E_INVALID_ARG`.
    sites: tests/test_cdb_hostfile_ratchet.c::test_excl_without_create_rejected
    tests: tests/test_cdb_hostfile_ratchet.c::test_excl_without_create_rejected
AC6: `cdb_hostfile_open` with `CREATE|EXCL` on a fresh path succeeds; a second `CREATE|EXCL` on the same existing path returns `CDB_E_EXISTS` (EEXIST→typed-status branch exercised).
    sites: tests/test_cdb_hostfile_ratchet.c::test_excl_create_then_exists
    tests: tests/test_cdb_hostfile_ratchet.c::test_excl_create_then_exists
AC7: Closing a handle twice (second call with fd already `-1`) is a safe no-op (fd<0 branch exercised, no double-close/crash).
    sites: tests/test_cdb_hostfile_ratchet.c::test_double_close_idempotent
    tests: tests/test_cdb_hostfile_ratchet.c::test_double_close_idempotent
AC8: Measured line coverage of `src/cdb_hostfile.c` after adding the new test is ≥ its pre-change coverage and meets the #18 ratchet target toward 100%; the coverage/ratchet gate passes. (Non-behavioral/measurement oracle: `llvm-cov report` per-file line% for `src/cdb_hostfile.c`.)
AC9: Any introduced `src/cdb_hostfile.c` change is limited to a genuine testability/UB seam, explicitly documented (what line was unreachable hermetically and why) in the PR; absent such documentation, `src/**` diff is empty. (Non-behavioral/process oracle: PR diff + justification.)
AC10: The new test file is registered by exactly one added `cdb_add_test` line and no other edit to `tests/CMakeLists.txt`; the suite builds clean under the strict warning set and all tests pass. (Non-behavioral oracle: `git diff` of `tests/CMakeLists.txt` = one added line; `ctest` green.)

## 6. Data classification
No user/personal data. Test artifacts: ephemeral host files under `CDB_TEST_TMPDIR` containing synthetic bytes only — **internal / non-sensitive**, unlinked in `tearDown`. No PII/PHI/cardholder/restricted data. No secrets. (Note: the backend itself creates DB files mode 0600 because a real DB may hold sensitive data — a property already covered by `test_hostfile.c`; not re-litigated here.)

## 7. Security, privacy & compliance requirements
- **Abuse/misuse cases are first-class** (FR2/AC1,AC2,AC4): NULL deref, integer-overflow offsets (CWE-190), bad/stale fd (EBADF→typed status) — all must return a typed status and fail closed, never crash or proceed. This hardens the untrusted-size/boundary handling of the storage backend.
- **Trust boundary to note for design (surface only):** `cdb_hostfile` sits at the OS-syscall boundary (pread/pwrite/fsync/ftruncate/open); offset/length values flow from layers above and are validated by `hf_offset_ok`. The abuse tests assert that validation is complete-mediation at this boundary. No new trust boundary introduced by test-only work.
- **No regime in play** (GDPR/HIPAA/PCI) for the test code. Hermeticity + no-prod-data mandates (master §4/§5) apply: synthetic data only, deterministic, no network/clock.
- **Fail-closed invariant under test:** every negative/abuse path asserts the typed error, matching the engine's crash-safety reliance on honest status returns.

## 8. Assumptions, risks & open questions
- **A1 (assumption):** `cdb_hostfile.fd`/`flags` are public struct fields, so a test can invalidate the fd (e.g. `close(hf.fd)`) to drive `CDB_E_IO`/fstat-fail paths hermetically with **no src seam**. If coverage proves otherwise, escalate via AC9.
- **A2 (assumption):** #18 is a per-file line-coverage ratchet measured as in `docs/dev/testing-and-coverage.md` (Clang source-based). Branch-coverage lift is desired but line% is the gating oracle (AC8).
- **R1 (risk):** EINTR retry loops (`hf_read`/`hf_program`/`hf_sync`/`hf_truncate`/open) and possibly the `read n==0`-already-covered vs torn-write branches may be **unreachable without signal injection or a function-pointer seam**. Introducing a seam violates FR6. — **Mitigation:** treat as documented carve-out; do not force a seam for a single line.
- **OQ1 (needs a decision before "done"):** If 100% line coverage of `cdb_hostfile.c` is **not** reachable without a src seam (EINTR paths), does #18 (a) accept the new floor short of 100% with the EINTR lines documented as hermetically-unreachable, or (b) authorize a minimal, reviewed testability seam (AC9)? **PO recommendation:** (a) — raise the ratchet to the hermetically-reachable maximum, document the EINTR residue, defer any seam to a separate issue. Architect/engineer decide.
- **OQ2:** Final site/test identifiers (Unity function names / nodeid form) to be confirmed by engineer; names above are intended targets for the requirement→site→test trace.