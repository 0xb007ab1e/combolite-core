# Requirements Spec — combolite-core `cdb_worker.c` coverage ratchet (ref #18)

## 1. Problem & business outcome
`src/cdb_worker.c` (worker pool / task queue, spec 5.9.6, M20) has uncovered error, edge, and branch paths. The #18 coverage ratchet forbids regressions and drives toward 100% C line coverage per module. Untested error/cleanup paths in a concurrency primitive are where silent corruption and leaks hide.

**Outcome (measurable):** C line coverage of `src/cdb_worker.c` rises toward 100% and **does not regress**; the module's branch/error paths gain explicit assertions. Success metric: post-change line coverage of `src/cdb_worker.c` ≥ its prior ratchet floor, trending to 100%, with every added path assertion-checked (not merely executed).

## 2. Scope & non-goals
**In scope**
- One NEW Unity test file (e.g. `tests/test_cdb_worker_ratchet.c`) with targeted unit tests for the five public functions and the internal loop of `cdb_worker.c`.
- Registration via a single `cdb_add_test(...)` line appended to `tests/CMakeLists.txt`.
- Hermetic tests in the existing style; explicit negative/abuse-path cases.

**Non-goals (explicit)**
- **No `src/` behavior change** — unless a genuine testability/UB seam is unavoidable, in which case it is called out as an open question for the architect (see §8), not made silently.
- No edit to `tests/CMakeLists.txt` beyond the added `cdb_add_test` line(s).
- No changes to other test files, no new build targets, no coverage-tooling/threshold changes, no refactor of the ratchet machinery.
- Not chasing genuinely unreachable lines by weakening assertions or adding dead test scaffolding.

## 3. Stakeholders & users
- **Consumers:** combolite-core maintainers; the #18 ratchet gate (coverage floor enforcement).
- **Users of the spec:** the architect (seam decisions) and the engineer (test authoring).
- **Sign-off:** combolite-core maintainer / repo owner via the ratchet + CI gates.

## 4. Functional requirements
Each is independently testable.

- **FR1 — Init guard & fallback paths.** Exercise `cdb_worker_pool_init` invalid-arg returns (NULL `pool`, NULL `env`) and synchronous-fallback acceptance (`nthreads == 0`, or NULL `ops`/`thread_create`/`mutex_create`/`cond_create`).
- **FR2 — Init resource-failure cleanup.** Exercise the mutex-create failure return, the `cond_work` and `cond_done` create-failure cleanup branches, and the `thread_create` mid-loop failure path (stop, join, destroy, zeroize).
- **FR3 — Init thread-count clamp.** Exercise `nthreads > CDB_WORKER_MAX_THREADS` clamping.
- **FR4 — Submit guards & synchronous execution.** Exercise `cdb_worker_pool_submit` invalid-arg returns (NULL `pool`, NULL `fn`); synchronous-mode immediate `fn(arg)` execution and `task_id` assignment including the `id == 0` wrap re-increment.
- **FR5 — Submit async enqueue & queue-full.** Exercise async enqueue (id, signal) and the `count >= CDB_WORKER_MAX_TASKS` → `CDB_E_BUFFER_TOO_SMALL` path.
- **FR6 — Wait paths.** Exercise `cdb_worker_pool_wait` invalid-arg (NULL `pool`), synchronous no-op (`nthreads == 0`), wait-all (`task_id == 0`), wait-specific found vs. not-found, and the stop/`break` termination.
- **FR7 — Destroy paths.** Exercise `cdb_worker_pool_destroy` early return (NULL `pool`, `nthreads == 0`) and full teardown (stop, broadcast, join, destroy, null-out).
- **FR8 — Worker loop paths.** Drive `worker_thread_loop` through: NULL-pool/NULL-ops early returns, task dispatch, empty-queue `cond_wait`/continue, ring compaction, and completion broadcast.
- **FR9 — Registration & hermeticity.** New file registered via one `cdb_add_test` line; tests hermetic (no network/wall-clock/shared-mutable-state/real FS beyond the existing harness pattern), every local initialized at declaration, every pointer guarded before deref.

## 5. Acceptance criteria
Behavioral ACs name the new test site (the test function added) and the test id (the registered ctest target `test_cdb_worker_ratchet`). "Zero src diff" is the intended default; a touched src site appears only under an approved §8 seam.

AC1: NULL `pool` and NULL `env` each make `cdb_worker_pool_init` return `CDB_E_INVALID_ARG`, asserted.
    sites: cdb_worker_pool_init
    tests: tests/test_cdb_worker_ratchet.c::test_init_rejects_null_args

AC2: With `nthreads == 0` (and separately with ops/thread hooks NULL), `cdb_worker_pool_init` returns `CDB_OK` and leaves `pool->nthreads == 0` (synchronous fallback), asserted.
    sites: cdb_worker_pool_init
    tests: tests/test_cdb_worker_ratchet.c::test_init_synchronous_fallback

AC3: A `mutex_create`/`cond_create` failure injected via a stub env makes `cdb_worker_pool_init` return the failing status and release any already-created primitives (no leak), exercising the `cond_work`/`cond_done` cleanup branches, asserted.
    sites: cdb_worker_pool_init
    tests: tests/test_cdb_worker_ratchet.c::test_init_resource_failure_cleanup

AC4: A `thread_create` failure on the Nth worker makes `cdb_worker_pool_init` stop/join/destroy, zeroize the pool, and return the failing status, asserted.
    sites: cdb_worker_pool_init
    tests: tests/test_cdb_worker_ratchet.c::test_init_thread_create_failure_cleanup

AC5: `cdb_worker_pool_init` with `nthreads > CDB_WORKER_MAX_THREADS` clamps `pool->nthreads` to `CDB_WORKER_MAX_THREADS`, asserted.
    sites: cdb_worker_pool_init
    tests: tests/test_cdb_worker_ratchet.c::test_init_clamps_thread_count

AC6: NULL `pool` and NULL `fn` each make `cdb_worker_pool_submit` return `CDB_E_INVALID_ARG`, asserted.
    sites: cdb_worker_pool_submit
    tests: tests/test_cdb_worker_ratchet.c::test_submit_rejects_null_args

AC7: In synchronous mode, `cdb_worker_pool_submit` runs `fn(arg)` immediately and, when `task_id` is non-NULL, writes a non-zero id; the `next_id` wrap case re-increments past 0, asserted.
    sites: cdb_worker_pool_submit
    tests: tests/test_cdb_worker_ratchet.c::test_submit_sync_executes_and_ids

AC8: With a full queue (`count >= CDB_WORKER_MAX_TASKS`), async `cdb_worker_pool_submit` returns `CDB_E_BUFFER_TOO_SMALL` and does not enqueue, asserted.
    sites: cdb_worker_pool_submit
    tests: tests/test_cdb_worker_ratchet.c::test_submit_queue_full

AC9: Async `cdb_worker_pool_submit` enqueues the task (id assigned, slot populated) and signals; a subsequently run worker executes it, asserted.
    sites: cdb_worker_pool_submit, worker_thread_loop
    tests: tests/test_cdb_worker_ratchet.c::test_submit_async_enqueue_and_run

AC10: NULL `pool` makes `cdb_worker_pool_wait` return `CDB_E_INVALID_ARG`; `nthreads == 0` makes it return `CDB_OK` without blocking, asserted.
    sites: cdb_worker_pool_wait
    tests: tests/test_cdb_worker_ratchet.c::test_wait_guard_and_sync_noop

AC11: `cdb_worker_pool_wait` returns after all tasks complete for `task_id == 0` (wait-all), for a specific completed id (found-then-done), and for an unknown id (not-found break), asserted.
    sites: cdb_worker_pool_wait
    tests: tests/test_cdb_worker_ratchet.c::test_wait_all_specific_and_unknown

AC12: NULL `pool` and a `nthreads == 0` pool each make `cdb_worker_pool_destroy` return without dereferencing env ops (no crash), asserted; and a full teardown nulls out `mutex`/`cond_work`/`cond_done` and sets `nthreads == 0`, asserted.
    sites: cdb_worker_pool_destroy
    tests: tests/test_cdb_worker_ratchet.c::test_destroy_guards_and_teardown

AC13: The worker loop is driven through dispatch, the empty-queue wait/continue branch, ring-buffer head compaction across ≥2 completed tasks, and the completion broadcast — observed via task side-effects and post-state assertions.
    sites: worker_thread_loop
    tests: tests/test_cdb_worker_ratchet.c::test_worker_loop_dispatch_and_compaction

AC14: Every NULL/negative abuse path passes NULL (or the out-of-range value) and ASSERTs the returned status/state; the suite contains explicit negative/abuse-path cases for each public function. (Verification: each public function has ≥1 negative-path assertion; satisfied by AC1/AC6/AC10/AC12 collectively.)
    sites: cdb_worker_pool_init, cdb_worker_pool_submit, cdb_worker_pool_wait, cdb_worker_pool_destroy
    tests: tests/test_cdb_worker_ratchet.c::test_init_rejects_null_args, tests/test_cdb_worker_ratchet.c::test_submit_rejects_null_args, tests/test_cdb_worker_ratchet.c::test_wait_guard_and_sync_noop, tests/test_cdb_worker_ratchet.c::test_destroy_guards_and_teardown

AC15 (non-behavioral): `src/cdb_worker.c` shows **zero diff** (no behavior change), OR any src change is confined to a single documented testability/UB seam explicitly approved per §8. Verified by the diff gate.

AC16 (non-behavioral): The new test file is registered by exactly one added `cdb_add_test(...)` line in `tests/CMakeLists.txt`; no other change to that file. Verified by diff review.

AC17 (non-behavioral): The added file follows existing test style, is hermetic (no network, no wall-clock dependence, no shared mutable global leakage between cases, no real-FS state beyond the established harness pattern), initializes every local at declaration, and guards every pointer before deref. Verified by review + clean run under the existing sanitizer/lint gates.

AC18 (non-behavioral): Measured C line coverage of `src/cdb_worker.c` does not regress against the #18 ratchet floor and moves toward 100%. Verified by the coverage/ratchet gate.

## 6. Data classification
- **Test source & synthetic fixtures (stub env, dummy task fns/args):** **public/internal** — no sensitive data. No PII/PHI/cardholder/restricted data touched.
- **Coverage reports:** **internal** — build metadata only.
- No production data, no secrets, no personal data anywhere in this change (`std-privacy` N/A).

## 7. Security, privacy & compliance requirements
- **No new attack surface** — test-only change; `src/` behavior unchanged (AC15).
- **Memory-safety discipline in the added code** (`std-cwe` CWE-119/125/476/457): initialize every local at declaration; guard every pointer before deref; bound all indices to `CDB_WORKER_MAX_TASKS`/`CDB_WORKER_MAX_THREADS` (AC17). Tests must run clean under the existing ASan/UBSan/LeakSanitizer gates.
- **Abuse-path proof** (`topic-testing` adversarial requirement): explicit NULL/negative/queue-full/injected-failure cases are mandatory, not optional (AC3, AC4, AC8, AC14).
- **Fail-closed assertion of status** (master §2): negative paths must ASSERT the returned `cdb_status`/state, never merely call-and-ignore.
- **Trust boundary to flag for design (not modeled here):** `cdb_worker` crosses a concurrency boundary (worker threads ↔ shared `pool` state under mutex). Tests must stay deterministic/hermetic around that boundary (inject failures via stub env rather than racing real threads where avoidable); the architect owns any threading-seam decision. No regulatory regime in play.
- **Compliance:** change-management traceability maintained — this spec's AC ids → #18 → PR → the new test → gate verdict (`workflow-issue-tracking`, `std-soc2`).

## 8. Assumptions, risks & open questions
- **[Assumption]** The test harness exposes a controllable `cdb_env`/ops (real via `cdb_faultenv`, or a local stub) sufficient to inject `mutex_create`/`cond_create`/`thread_create` failures and to drive `worker_thread_loop` deterministically. If no existing mechanism supports fault injection of these hooks, a local in-test stub env is the intended approach (test-only, not a src change).
- **[Open question — needs decision before implementation]** Do AC3/AC4 (resource-failure & thread-create-failure cleanup) require a testability seam in `cdb_worker.c`, or are they fully reachable via a stub env with no src edit? Default is **no src change**; if a genuine seam/UB concern is found, the engineer must **call it out** and the architect approves it as the sole, documented exception under AC15 — never a silent edit.
- **[Open question]** Is `worker_thread_loop` reachable/assertable purely through the public API in synchronous and stubbed-async modes, or must a task be run on a real worker thread? Prefer the deterministic/stubbed route to keep tests hermetic.
- **[Risk — Low]** Some branches (e.g. specific cond-hook-NULL combinations) may be genuinely unreachable; if so, document which lines remain and why, rather than forcing coverage with contrived or assertion-weak tests.
- **[Risk — Low]** Flaky real-thread timing. Mitigation: favor synchronous/stubbed drives; if real threads are used, synchronize via the pool's own wait primitives, never sleeps.
- **[Assumption]** `cdb_add_test(<name>)` derives the build target/ctest id from the file basename (`test_cdb_worker_ratchet`); the test ids in §5 track that basename and are refined by the engineer to final Unity `RUN_TEST` names.