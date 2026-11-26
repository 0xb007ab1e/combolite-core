Design written to `.sdlc/design.md`. Summary of the edit addressing revision feedback below.

## Edits made (revision)

**rule_0206 `concurrency-design:async:async-model` (was 0.10) — fixed by adding an explicit §4 Concurrency Model** that states, for the `cdb_worker` SUT and the test harness:
- **Task structure / bounded lifetime** — workers run `worker_thread_loop` gated by `pool->stop`; created in `init`, **joined** in `destroy`/init-failure; no detached/fire-and-forget threads.
- **Loop never blocked during work** — mutex is released around `fn(task_arg)` (lines 42–44); the guarded critical section (the event-loop analogue) stays unblocked, user/CPU work runs outside the lock.
- **Cancellation** — cooperative `stop` flag + `cond_broadcast` wakes blocked workers/waiters, then bounded `thread_join`; leak-free teardown.
- **Backpressure** — fixed-capacity ring; `submit` fails closed with `CDB_E_BUFFER_TOO_SMALL` when full, never blocks the producer or grows unbounded.
- **Test-harness model** — deterministic synchronous/single-step stub drive; real threads (if any) synchronized via pool primitives, **never `sleep`**; every started thread torn down within its case.

This was the only substantive change required; no working design content regenerated. (No prior `design.md` existed on disk — the feedback was on my ephemeral prior output — so I authored the full artifact with the concurrency section incorporated.)

## Design (returned) + manifest

Components: read-only SUT `src/cdb_worker.c`; new `tests/test_cdb_worker_ratchet.c` (Unity suite + in-test controllable stub `cdb_env`/`cdb_ops` with fail-at-Nth injection); one appended `cdb_add_test` line. Trust boundary = untrusted caller→public API + the worker/shared-pool concurrency boundary; STRIDE reduces to **D** (fixed ring + fail-closed queue-full) and **E** (use-after-free/leak on error paths → ASan/UBSan/Leak gates assert no-leak). ADRs: zero-src-diff via stub env; deterministic-over-racing; one file + one register line; assert-don't-just-execute; document unreachable lines. Site/test names kept verbatim-consistent with the spec's `sites:`/`tests:` sub-lines.

```json
{"modules": [
  {"name": "cdb_worker_ratchet_tests", "paths": ["tests/test_cdb_worker_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New Unity suite raising src/cdb_worker.c line coverage toward 100%: a test-only controllable stub cdb_env/cdb_ops (fail-at-Nth-call injection) plus cases AC1-AC14 covering init guard/fallback/clamp/resource-failure-cleanup/thread-create-failure-cleanup, submit guards/sync/async-enqueue/queue-full, wait guard/sync/all/specific/unknown/stop-break, destroy guards/teardown, and worker_thread_loop dispatch+empty-queue-wait+ring-compaction+broadcast. Test sites: test_init_rejects_null_args, test_init_synchronous_fallback, test_init_resource_failure_cleanup, test_init_thread_create_failure_cleanup, test_init_clamps_thread_count, test_submit_rejects_null_args, test_submit_sync_executes_and_ids, test_submit_queue_full, test_submit_async_enqueue_and_run, test_wait_guard_and_sync_noop, test_wait_all_specific_and_unknown, test_destroy_guards_and_teardown, test_worker_loop_dispatch_and_compaction. Registered by exactly one appended cdb_add_test(test_cdb_worker_ratchet) line; zero src behavior change; hermetic, every local initialized at declaration, every pointer NULL-guarded, negative paths assert returned status. Concurrency per design S4: synchronous/single-step stub drive, bounded+joined thread lifetimes, no wall-clock sync.", "depends_on": []}
]}
```

## Status
- **Design:** complete, `.sdlc/design.md`.
- **Revision feedback:** addressed (concurrency model §4).
- **Gate status:** no tests/scanners run (design phase).
- **Gate requests awaiting approval:** none (no commit/push/outward actions taken).
- **Further delegation:** 1 engineer slice (single module, test-only, no src change).