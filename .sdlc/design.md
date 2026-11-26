Explored. `he_*` statics are reachable only through the `cdb_env` ops table (positional init order in `hostenv_ops` matches the header field order — verified). Within-process advisory-lock BUSY is reachable (flock is per-OFD; two `open()`s conflict). Design follows.

---

# Design — cdb_hostenv coverage ratchet (#18)

## 1. Context & shape
Brownfield, test-only increment. One new hermetic Unity suite drives every op `cdb_hostenv_init` installs, through the public `cdb_env` ops table, hitting success + reachable error/edge/abuse branches to raise C line coverage of `src/cdb_hostenv.c` toward the #18 ratchet target. **No `src/` change** (default; AC10 seam only if a genuine UB/testability need appears — none found).

## 2. Components
- **`tests/test_cdb_hostenv_ratchet.c`** (new) — the suite. `setUp`/`tearDown` manage a per-test scratch subdir under `CDB_TEST_TMPDIR`; `main` runs the six test functions via `RUN_TEST`. Obtains ops via a stack `cdb_hostenv he; cdb_env env; cdb_hostenv_init(&he,&env);` then calls `env.ops->FIELD(env.ctx, …)`.
- **`tests/CMakeLists.txt`** — exactly one added `cdb_add_test(test_cdb_hostenv_ratchet)` line under the #18 ratchet block. No other edit.

## 3. Interfaces (invocation contract)
All calls go through `const cdb_env_ops *` (no direct linkage to the `static he_*` symbols — they aren't externally linkable; ADR-1). The suite depends only on `combolite/cdb_env.h` + `combolite/cdb_storage.h` + `unity.h`, matching `test_hostfile.c` style (`_POSIX_C_SOURCE 200809L`, every local initialized at declaration, pointer guarded before deref).

## 4. Data flow
```
test fn → env.ops->op(env.ctx, args) → he_op → POSIX call → errno
                                   ← cdb_status ← errno_status()/mapping
test ASSERTs status + output buffer
```
Fixtures: synthetic paths/bytes in the temp subdir; `/dev/urandom` output discarded. No production data, no secrets, no wall-clock value assertions (AC9).

## 5. Trust boundary — STRIDE (flag-only, no model change)
`cdb_hostenv` is the **core ↔ OS** boundary (filesystem, RNG, locks, threads). OS `errno`/return values are the **untrusted inputs**; tests verify the *mapping* (ENOENT→`CDB_E_NOT_FOUND`, other→`CDB_E_IO`, ENOTEMPTY→`CDB_E_STATE`, EBUSY/EWOULDBLOCK→`CDB_E_BUSY`, ETIMEDOUT→`CDB_E_TIMEOUT`), they do not re-implement it.
- **S/E** — n/a (no auth/privilege surface; test-only).
- **T** — status-mapping fidelity is the integrity property under test.
- **R** — n/a.
- **I** — RNG bytes discarded, never logged; no leak (master §5).
- **D** — contention paths (`EBUSY`, cond timeout, second exclusive lock) are the fail-closed guards; asserted per AC5/AC7 (`std-cwe` CWE-476/CWE-20).
No new attack surface; production behavior unchanged.

## 6. Reachable vs. fault-only (AC2 coverage plan)
**Reachable without fault injection (must cover):**
- Mapping errors via real OS conditions: `he_exists`/`he_sync_dir` ENOTDIR→`CDB_E_IO` (stat/open a path *under a regular file*); `he_remove`/`he_rmdir`/`he_mkdir` ENOENT→`CDB_E_NOT_FOUND`; `he_rmdir` non-empty→`CDB_E_STATE`; `he_mkdir` EEXIST→`CDB_OK`.
- `he_open` slot exhaustion→`CDB_E_BUFFER_TOO_SMALL` (open `CDB_HOSTENV_MAX_FILES`=16 then one more) + flag translations (CREATE/READONLY/EXCL).
- `he_list` "."/".." skip + early-stop (callback returns nonzero).
- `he_sleep` `ns<=0` early return.
- `he_mutex_trylock` EBUSY→`CDB_E_BUSY`; `he_cond_wait` positive-timeout ETIMEDOUT→`CDB_E_TIMEOUT`.
- `he_lock_open` second exclusive open→`CDB_E_BUSY` (two OFDs; ADR-5); `he_lock_close(NULL)` no-op.
- All NULL-guard→`CDB_E_INVALID_ARG` + destroy/close(NULL) no-ops (AC8).

**Fault-only (not reachable from userspace; justify each as unreachable line for AC2, do not force / no src seam):** every `EINTR` retry continuation (`he_sync_dir`, `he_random`, `he_lock_open`); `malloc==NULL`→`CDB_E_BUFFER_TOO_SMALL` branches; `pthread_mutexattr/condattr/*_init/settype/setclock` + `pthread_create` failure→`CDB_E_IO`; `clock_gettime` failure→`CDB_E_UNSUPPORTED` (`he_now`/`he_mono`/`he_cond_wait`); `pthread_mutex_lock/unlock`/`cond_signal/broadcast`/`cond_wait` returning nonzero→`CDB_E_IO`. These require fault injection absent from this suite's scope (§8 assumption).

## 7. Test-function ↔ AC map (named-site traceability — matches ideation sites)
| Test fn | ACs | src sites exercised |
|---|---|---|
| `test_time_random_list_ops` | AC3 | `he_now`,`he_mono`,`he_random`,`he_list`,`he_sleep`,`he_alloc`,`he_free` |
| `test_fs_ops_and_error_mapping` | AC4 | `he_open`,`he_remove`,`he_rename`,`he_mkdir`,`he_rmdir`,`he_exists`,`he_sync_dir` |
| `test_sync_primitives` | AC5 | `he_mutex_create/trylock/lock/unlock/destroy`,`he_cond_create/signal/broadcast/wait/destroy` |
| `test_thread_run_join` | AC6 | `he_thread_create`,`he_thread_join`,`he_thread_trampoline` |
| `test_advisory_lock` | AC7 | `he_lock_open`,`he_lock_close` |
| `test_null_and_abuse_paths` | AC8 | all NULL-guarded mutex/cond/thread/lock entries |
AC1/AC2/AC9 are suite-level (`combolite-core:test_cdb_hostenv_ratchet`).

## 8. Key ADRs
- **ADR-1 — Invoke via ops table only.** Statics aren't externally linkable; the ops table is the public contract and the real integration surface. Call `env.ops->field(env.ctx,…)`.
- **ADR-2 — No `src/` seam.** All reachable branches hit via ops + genuine OS error conditions. Fault-only lines are justified in the PR, never contorted (AC10 → "`src/` unchanged").
- **ADR-3 — Single atomic slice.** Test file + the one CMake line are one engineer's slice (respects "don't edit `tests/CMakeLists.txt` beyond the registration line"; parallel-edit atomicity).
- **ADR-4 — Hermeticity.** Per-test scratch dir `CDB_TEST_TMPDIR/hostenv_ratchet_<pid>/…`, created in `setUp`, fully removed in `tearDown`; sanitizer/leak-clean; re-run deterministic (AC9).
- **ADR-5 — Within-process `CDB_E_BUSY`.** `flock` locks are per-open-file-description; a second `he_lock_open(exclusive)` on the same path uses a distinct OFD and yields `EWOULDBLOCK`→`CDB_E_BUSY`. No child process needed (resolves §8 open question).
- **ADR-6 — Short positive cond timeout.** `he_cond_wait` with ~1 ms timeout, no signaler → `CDB_E_TIMEOUT`; well under suite budget, no absolute-time reliance (mitigates flakiness risk).

## 9. Definition of done
Suite builds + runs green under the existing harness (incl. sanitizer/leak build); `src/cdb_hostenv.c` line coverage strictly > baseline and meets the #18 ratchet (gate PASS); PR states `src/` unchanged; no secrets; one CMake line only.

---

## MODULE MANIFEST

```json
{"modules": [
  {"name": "test_cdb_hostenv_ratchet", "paths": ["tests/test_cdb_hostenv_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity suite driving every cdb_hostenv op via the cdb_env ops table (success + reachable error/edge/abuse branches: he_now/he_mono/he_random/he_list/he_sleep/he_alloc/he_free in test_time_random_list_ops; he_open/he_remove/he_rename/he_mkdir/he_rmdir/he_exists/he_sync_dir in test_fs_ops_and_error_mapping; mutex+cond in test_sync_primitives; he_thread_create/he_thread_join/he_thread_trampoline in test_thread_run_join; he_lock_open/he_lock_close in test_advisory_lock; all NULL-guards in test_null_and_abuse_paths) to raise src/cdb_hostenv.c line coverage toward the #18 ratchet, plus exactly one cdb_add_test(test_cdb_hostenv_ratchet) registration line added to tests/CMakeLists.txt. No src/ behavior change.", "depends_on": []}
]}
```

**Return summary** — Design complete: one atomic slice (new `tests/test_cdb_hostenv_ratchet.c` + one `cdb_add_test` line), six test functions mapped to AC3–AC8 with named-site traceability consistent with ideation. Confirmed ops-table reachability and positional-init field order; resolved the two §8 open questions (within-process `CDB_E_BUSY` via distinct OFDs; short positive cond timeout). Fault-only lines (EINTR/malloc-fail/pthread-attr/clock_gettime failures) enumerated as justified-unreachable for AC2 — **no `src/` seam needed**. **Decisions/ADRs:** ADR-1..6 above. **Gate/test status:** design-time only; no code written, no commits. **Gate requests awaiting human approval:** none (no commit/push/PR performed — gated per `workflow-gated-actions`). **Further delegation:** none — single-engineer slice.