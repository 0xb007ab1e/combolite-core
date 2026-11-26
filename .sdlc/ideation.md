# Requirements Spec — cdb_hostenv coverage ratchet (#18)

## 1. Problem & business outcome
`src/cdb_hostenv.c` (POSIX host-environment adapter: file/dir ops, time, RNG, mutex/cond/thread, advisory locks) has uncovered error/edge/branch paths. The #18 coverage ratchet fails-closed when C line coverage of a tracked unit regresses or sits below target. **Outcome:** raise measured C **line coverage of `src/cdb_hostenv.c` toward 100%**, covering the remaining error/edge/branch paths, so the #18 ratchet for this unit advances and stays green — without changing production behavior.

**Success metric:** line coverage of `src/cdb_hostenv.c` strictly increases vs. the pre-change baseline and reaches the ratchet target (≈100% line; remaining gaps are only lines genuinely unreachable from userspace, each explicitly justified).

## 2. Scope & non-goals
**In scope**
- One NEW hermetic Unity test file `tests/test_cdb_hostenv_ratchet.c` exercising `cdb_hostenv_init` and every `cdb_env_ops` entry it installs, via the public `cdb_env` ops table — success, error, edge, and negative/abuse paths.
- A single `cdb_add_test(test_cdb_hostenv_ratchet)` registration line in `tests/CMakeLists.txt`.

**Non-goals / out of scope**
- NO production behavior change. A `src/cdb_hostenv.c` edit is allowed **only** for a genuine testability/UB seam, must be explicitly called out as a flagged finding, and must preserve observable behavior.
- No edits to `tests/CMakeLists.txt` beyond the one registration line; no edits to other tests, build config, or the ratchet tooling.
- No coverage work on any other source unit.
- No non-hermetic tests (no network, no reliance on wall-clock values, no shared/global fixtures outside the temp dir).

## 3. Stakeholders & users
- **Owner/author:** johnannis@fablabfortsmith.org (test author).
- **Consumers:** combolite-core maintainers; the #18 coverage-ratchet CI gate.
- **Sign-off:** combolite-core reviewer (security-focused review required if any `src/` seam is touched) + green ratchet/gate run.

## 4. Functional requirements
- **FR1** — New test file `tests/test_cdb_hostenv_ratchet.c` registered via a single `cdb_add_test` line; builds and runs under the existing harness.
- **FR2** — Cover success paths of the pure/always-available ops: `he_now`, `he_mono`, `he_random`, `he_alloc`/`he_free`, `he_sleep` (incl. `ns <= 0` early return), `he_list` (entries present, "."/".." skipped, early-stop when callback returns non-zero).
- **FR3** — Cover filesystem ops success + error mapping: `he_open` (incl. slot-full → `CDB_E_BUFFER_TOO_SMALL` and flag translations), `he_remove`, `he_rename`, `he_mkdir` (new, already-exists→OK, error), `he_rmdir` (empty→OK, non-empty→`CDB_E_STATE`, missing→mapped), `he_exists` (present/absent/error), `he_sync_dir` (valid dir, bad path → `errno_status`). Assert `ENOENT`→`CDB_E_NOT_FOUND` vs other errno→`CDB_E_IO` distinction where reachable.
- **FR4** — Cover sync primitives: `he_mutex_create`/`lock`/`trylock` (incl. `EBUSY`→`CDB_E_BUSY`)/`unlock`/`destroy`; `he_cond_create`/`signal`/`broadcast`/`wait` (immediate and timeout→`CDB_E_TIMEOUT`)/`destroy`.
- **FR5** — Cover threads: `he_thread_create` + `he_thread_join` happy path (trampoline runs `fn`).
- **FR6** — Cover advisory locks: `he_lock_open` (acquire, second exclusive open → `CDB_E_BUSY`), `he_lock_close` (incl. NULL no-op).
- **FR7** — Explicit negative/abuse paths: pass `NULL` for guarded `out`/arg/handle parameters to `he_mutex_*`, `he_cond_*`, `he_thread_*`, `he_lock_open` and ASSERT the returned `CDB_E_INVALID_ARG`; call destroy/close with `NULL` and ASSERT no crash.
- **FR8** — Hermeticity: all filesystem work confined to the harness temp dir (`CDB_TEST_TMPDIR`), created/cleaned per test; tests pass under sanitizers and leak-check with no leaks.

## 5. Acceptance criteria
AC1: `tests/test_cdb_hostenv_ratchet.c` exists, is registered by exactly one added `cdb_add_test(test_cdb_hostenv_ratchet)` line in `tests/CMakeLists.txt`, and the suite builds and runs green.
    sites: tests/test_cdb_hostenv_ratchet.c, tests/CMakeLists.txt
    tests: combolite-core:test_cdb_hostenv_ratchet
AC2: Measured C line coverage of `src/cdb_hostenv.c` is strictly greater than the pre-change baseline and meets the #18 ratchet target; the ratchet gate returns PASS.
    sites: tests/test_cdb_hostenv_ratchet.c
    tests: combolite-core:test_cdb_hostenv_ratchet
AC3: Pure/time/RNG/list ops return `CDB_OK` and expected outputs; `he_list` skips "."/".." and stops early when the callback returns non-zero; `he_sleep` with `ns<=0` returns without sleeping.
    sites: he_now, he_mono, he_random, he_list, he_sleep
    tests: tests/test_cdb_hostenv_ratchet.c::test_time_random_list_ops
AC4: Filesystem ops return `CDB_OK` on success and the documented status on failure — `he_open` slot-exhaustion → `CDB_E_BUFFER_TOO_SMALL`; `he_rmdir` non-empty → `CDB_E_STATE`; missing paths → `CDB_E_NOT_FOUND`; other errno → `CDB_E_IO`; `he_mkdir` existing dir → `CDB_OK`.
    sites: he_open, he_remove, he_rename, he_mkdir, he_rmdir, he_exists, he_sync_dir
    tests: tests/test_cdb_hostenv_ratchet.c::test_fs_ops_and_error_mapping
AC5: Mutex and cond ops cover create/signal/wait/destroy; `he_mutex_trylock` on a held mutex returns `CDB_E_BUSY`; `he_cond_wait` with a positive timeout and no signal returns `CDB_E_TIMEOUT`.
    sites: he_mutex_create, he_mutex_trylock, he_cond_wait, he_cond_signal, he_cond_destroy, he_mutex_destroy
    tests: tests/test_cdb_hostenv_ratchet.c::test_sync_primitives
AC6: `he_thread_create`+`he_thread_join` run the supplied function and return `CDB_OK`; join frees the handle (no leak under sanitizer).
    sites: he_thread_create, he_thread_join, he_thread_trampoline
    tests: tests/test_cdb_hostenv_ratchet.c::test_thread_run_join
AC7: `he_lock_open` acquires an advisory lock; a second exclusive open of the same path returns `CDB_E_BUSY`; `he_lock_close` releases and tolerates `NULL`.
    sites: he_lock_open, he_lock_close
    tests: tests/test_cdb_hostenv_ratchet.c::test_advisory_lock
AC8: Every NULL-guarded parameter path returns `CDB_E_INVALID_ARG` (mutex/cond/thread create, lock_open with NULL path/out, cond_wait with NULL cond/mutex), and destroy/close with `NULL` are safe no-ops.
    sites: he_mutex_create, he_mutex_lock, he_mutex_trylock, he_mutex_unlock, he_cond_create, he_cond_signal, he_cond_broadcast, he_cond_wait, he_thread_create, he_thread_join, he_lock_open, he_mutex_destroy, he_cond_destroy, he_lock_close
    tests: tests/test_cdb_hostenv_ratchet.c::test_null_and_abuse_paths
AC9: Tests are hermetic — all FS artifacts live under `CDB_TEST_TMPDIR`, are cleaned up, and the suite passes with no leaks/UB under the sanitizer build; re-running yields identical results.
    sites: tests/test_cdb_hostenv_ratchet.c
    tests: combolite-core:test_cdb_hostenv_ratchet
AC10: Any `src/cdb_hostenv.c` change is a flagged, behavior-preserving testability/UB seam explicitly documented in the PR; if none is needed, the PR states `src/` is unchanged. (Non-behavioral — process/disclosure.)

## 6. Data classification
- **Test fixtures & temp files** (paths, bytes written to scratch files, RNG output buffers): **internal / non-sensitive** — synthetic, generated in the harness temp dir. No PII/PHI/cardholder/restricted data.
- **No production data** is read or copied into tests (master §5). `/dev/urandom` reads during `he_random` tests are discarded, never logged.
- Net classification: **public/internal**; no regulated-data handling obligations triggered.

## 7. Security, privacy & compliance requirements
- **No new attack surface:** test-only change; production library behavior is unchanged (enforced by AC10).
- **Abuse-path coverage is a requirement, not optional** (AC8): NULL/invalid-arg and contention (`EBUSY`/timeout/second-lock) paths are exercised and asserted — these are the fail-closed guards of the host boundary (`std-cwe` CWE-476/CWE-20).
- **Trust boundary to note for design (flag only):** `cdb_hostenv` is the boundary between core and the OS (filesystem, RNG, locks, threads). Tests must treat OS errno/return values as the untrusted inputs being mapped; they verify the mapping, not re-implement it. No threat-model change — surfaced for awareness only.
- **No secrets** in tests, fixtures, or logs; nothing committed beyond the test source and one CMake line (`workflow-secrets`, `workflow-git`).
- **Determinism/hermeticity** (AC9) is a compliance requirement of the §4 testing mandate: no wall-clock value assertions, no network, no shared mutable state; sanitizer/leak-clean.
- **Regulatory regime:** none in play (no GDPR/HIPAA/PCI data).

## 8. Assumptions, risks & open questions
- **Assumption** — the static `he_*` ops are reachable from tests only via the `cdb_env` ops table returned by `cdb_hostenv_init` (not directly linkable). Tests invoke through `env.ops->…`. *(Verify at design time; if a symbol is unreachable that way, note it as an unreachable-line justification for AC2.)*
- **Assumption** — the #18 ratchet measures **line** coverage per unit; some branches (e.g. `EINTR` retry loops in `he_sync_dir`/`he_random`/`he_lock_open`, malloc-failure branches, `pthread_*attr` failures) are **not deterministically reachable** without fault injection. **Risk:** 100% line may be unreachable. *Mitigation:* target the ratchet threshold, not a hard 100%; list each genuinely unreachable line with a one-line reason rather than contorting tests or adding src seams.
- **Risk** — `he_cond_wait` timeout test could be slow/flaky. *Mitigation:* use a short positive timeout with no signaler and assert `CDB_E_TIMEOUT`; keep it well under the suite time budget; no reliance on absolute time.
- **Risk** — advisory-lock `CDB_E_BUSY` test relies on same-process second open semantics (`flock` on a different fd/OFD). *Open question for architect/engineer:* confirm a within-process second `he_lock_open` reliably yields `EWOULDBLOCK` on the target platform; if not, use a child process or mark the busy branch justified.
- **Open question** — exact baseline coverage number and the ratchet's required delta/target for `src/cdb_hostenv.c` (needed to confirm AC2 passes). Decide before "done."
- **Decision needed before design** — whether any testability/UB seam in `src/` is actually required (default: **no**; prefer ops-table invocation + fault-free reachable paths).