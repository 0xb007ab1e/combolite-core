# Requirements Spec — combolite-core: `cdb_coord.c` test-coverage increment (#18 ratchet)

## 1. Problem & business outcome
`src/cdb_coord.c` (the multi-process coordinator: join/election, heartbeat/liveness, baton handover, id-block claiming, slot lifecycle) is load-bearing and parses untrusted on-disk records, yet its error/edge/branch paths are under-exercised. The #18 coverage ratchet forbids regressions and drives line coverage up. **Outcome:** raise measured C **line coverage of `src/cdb_coord.c` toward 100%** on the existing gcov/coverage gate, closing remaining error/edge/branch paths (esp. negative/abuse paths on the untrusted-input decoder), with **zero production-behavior change** — measured as a positive coverage delta for this one file and a still-green ratchet.

## 2. Scope & non-goals
**In scope**
- One NEW hermetic Unity test file (e.g. `tests/test_cdb_coord_ratchet.c`) of targeted unit/negative tests against `cdb_coord.c`.
- Exercising remaining uncovered error/edge/branch paths: decoder rejection paths, no-clock / no-list / no-lock degraded paths, not-joined (`CDB_E_STATE`) guards, overflow/busy returns, abuse/NULL inputs.
- A single `cdb_add_test(...)` registration line (plus sibling lines only if more than one new file).

**Non-goals (explicitly out)**
- No change to `src/cdb_coord.c` or any production source **unless** a genuine testability/UB seam is unavoidable (§7 AC9) — then it is called out, minimal, and separately justified.
- No edits to `tests/CMakeLists.txt` beyond the new `cdb_add_test` line(s).
- No new functional behavior, protocol change, API change, or refactor.
- Not chasing 100% on other files; not a benchmark; no network/wall-clock/real-filesystem dependence.

## 3. Stakeholders & users
- **Requesting role / owner:** combolite-core maintainers (coverage-ratchet owner). Sign-off: the SDLC gate (coverage + build + sanitizer + ratchet non-regression) plus maintainer review.
- **Consumers:** downstream engineers relying on the ratchet as a guard; CI.
- **Author/attribution:** john.annis@fablabfortsmith.org.

## 4. Functional requirements
- **FR1** New tests cover remaining decoder rejection paths of `cdb_coord_decode` on malformed/corrupt/unsupported untrusted bytes (bad magic, wrong order byte, bad CRC, wrong epoch, out-of-range role/flags/req_kind/nblocks, non-zero reserved regions).
- **FR2** New tests exercise degraded-environment branches of the scan/liveness/clock paths (absent `list`, absent `mono`/`now`, no-lock vs lock-hook, `wall_stale`) that current suites leave uncovered.
- **FR3** New tests exercise the not-joined / bad-state guards returning `CDB_E_STATE`, and the `CDB_E_OVERFLOW` / `CDB_E_BUSY` edge returns (e.g. `claim_block` at `CDB_COORD_MAX_BLOCKS`, `remove_slot` without `holding_all`).
- **FR4** Tests include explicit **negative/abuse-path** cases: pass `NULL` / negative / boundary inputs on the paths where the module is contracted to reject, and ASSERT the returned status (fail-closed), never relying on a crash-free run alone.
- **FR5** Each new local is initialized at declaration and every pointer is guarded before deref (gate-friction avoidance); tests follow existing file style and the Unity `setUp`/`tearDown`/`RUN_TEST` structure.
- **FR6** The new file(s) are registered via `cdb_add_test` with no other `tests/CMakeLists.txt` change; the whole suite builds and runs under the project's sanitizer/warning flags.
- **FR7** The #18 coverage ratchet and all existing tests still pass (no regression).

## 5. Acceptance criteria (pass/fail oracle per requirement)
AC1: Measured line coverage of `src/cdb_coord.c` strictly increases vs. the pre-change baseline on the same coverage gate/run (delta > 0); no line previously covered becomes uncovered.
    sites: src/cdb_coord.c
    tests: tests/test_cdb_coord_ratchet.c
AC2: `cdb_coord_decode` returns `CDB_E_CORRUPT` for bad magic / mismatched order byte / bad CRC, `CDB_E_UNSUPPORTED` for a wrong epoch, and `CDB_E_MALFORMED` for each of out-of-range role, unknown flag bit, out-of-range `req_kind`, `nblocks > CDB_COORD_MAX_BLOCKS`, and each non-zero reserved-region case — one asserting test per branch.
    sites: cdb_coord_decode, zero
    tests: tests/test_cdb_coord_ratchet.c::test_decode_rejects_malformed
AC3: A round-trip `cdb_coord_encode`→`cdb_coord_decode` with a fully populated record (incl. `nblocks` blocks) returns `CDB_OK` and reproduces every field, and `cdb_coord_beats` returns the documented strict ordering across the `req_time`→`priority`→`session` tiebreak chain (including the equal-operands false case).
    sites: cdb_coord_encode, cdb_coord_decode, cdb_coord_beats
    tests: tests/test_cdb_coord_ratchet.c::test_encode_decode_roundtrip, tests/test_cdb_coord_ratchet.c::test_beats_ordering
AC4: On a coordinator whose env lacks a monotonic clock and/or lacks `list`/lock hooks, the exercised entry points return their contracted status (e.g. degraded liveness counts peers dead; `cdb_coord_clock` falls back) without UB; the test asserts the returned status/value on each degraded branch.
    sites: mono_now, wall_now, scan, settle_liveness, cdb_coord_clock
    tests: tests/test_cdb_coord_ratchet.c::test_degraded_env_paths
AC5: Calling state-guarded entry points before join (or after leave) returns `CDB_E_STATE` where contracted; `claim_block` at `CDB_COORD_MAX_BLOCKS` returns `CDB_E_OVERFLOW`; `remove_slot` without `holding_all` (and out-of-range slot) returns `CDB_E_STATE`. Each asserted explicitly.
    sites: beat_body, baton_try_body, reserve_tx_body, claim_block_body, remove_slot_body, set_journal_body, publish_pin_body
    tests: tests/test_cdb_coord_ratchet.c::test_state_and_overflow_guards
AC6: Every negative/abuse case passes NULL/negative/boundary input on a reject-contracted path and ASSERTs the returned `cdb_status` (fail-closed); no abuse case asserts only "did not crash". Verified by inspection: each such test contains a `TEST_ASSERT_*` on the status/output.
    sites: cdb_coord_decode, cdb_coord_read_slot, read_file
    tests: tests/test_cdb_coord_ratchet.c::test_abuse_null_and_bounds
AC7: The suite is hermetic — it uses the in-memory fault env (`cdb_faultenv`)/virtual clock only, makes no real network, wall-clock-timing, or outside-tree filesystem calls, and is deterministic/order-independent (passes repeatedly and under the sanitizer build). Oracle: test runs green ≥2 consecutive times and under `CDB_SANITIZE` with no leak/UB report.
AC8: `tests/CMakeLists.txt` diff contains only added `cdb_add_test(...)` line(s) for the new file(s) — no other lines changed/removed. (`git diff tests/CMakeLists.txt` shows additions only.)
AC9: `git diff` touches no file under `src/` **unless** a testability/UB seam was unavoidable; if present, the src diff is minimal, behavior-preserving, called out in the PR with justification, and carries its own red→green regression evidence. Oracle: `git diff --stat src/` is empty, or the sole src hunk is justified and flagged.
    sites: src/cdb_coord.c
    tests: tests/test_cdb_coord_ratchet.c
AC10: Full existing test suite + #18 coverage ratchet pass (no regression); build is warning-clean under `${CDB_WARNINGS}`. Oracle: `ctest` all-green and the ratchet gate reports non-regression.
AC11: The change references #18 (and is traceable requirement→issue→PR→test). Oracle: PR/commit body cites #18.

## 6. Data classification
- **Source code & test fixtures** — *internal/public* (OSS project source); no PII/PHI/cardholder/restricted data.
- **Synthetic coordinator records / db_id / session bytes in tests** — *public*, hard-coded synthetic constants (e.g. `{1,2,…,16}`); no real personal or production data (satisfies master §5 "no production data in tests").
- No new data is collected, stored, or transmitted; nothing forces special retention/handling.

## 7. Security, privacy & compliance requirements
- **Trust boundary to flag for design (not to model here):** `cdb_coord_decode`/`read_file` parse **untrusted on-disk bytes** (another process's or a corrupt/hostile coordinator file) — file→parser boundary. These coverage tests are the *proof of fail-closed input handling* (CWE-20 improper input validation, CWE-125 over-read via `nblocks`/reserved-region bounds). Abuse-path tests (AC6) must assert typed-status rejection, never silent acceptance — aligns with `@rules/topic-testing.md` adversarial-testing intent and master §4 negative/abuse-path mandate.
- **No new attack surface, authz, secrets, or network** introduced — tests only.
- **Abuse/misuse cases in scope:** malformed/corrupt/unsupported/boundary coordinator records (AC2, AC6); degraded/missing-capability environments (AC4). Out of scope: concurrency/race fuzzing, coverage-guided fuzzing (separate gate).
- **Regulatory regime:** none (GDPR/HIPAA/PCI N/A — no personal/cardholder/health data).
- **Privacy:** N/A — no personal data touched.

## 8. Assumptions, risks & open questions
- **Assumption:** the coverage/ratchet gate measures `src/cdb_coord.c` line coverage and the engineer can obtain a per-file gcov baseline to target the actually-uncovered lines (AC1's delta is the authoritative oracle; the per-path ACs name likely clusters, not an exhaustive list).
- **Assumption:** existing `cdb_faultenv` + `cdb_faultenv_on_sleep`/`advance` primitives are sufficient to reach the degraded-env and timeout branches hermetically (patterns exist in `test_coord*`); no new test-support code needed.
- **Risk (low):** some residual branches may be unreachable without a production seam (e.g. a storage-sync failure mid-`take_slot`). **Mitigation:** prefer fault-injection via `cdb_faultenv`; only if still unreachable, surface a seam under AC9 with justification rather than forcing an unsound change. Reaching *toward* 100%, not a hard 100% mandate, absorbs genuinely-unreachable defensive lines.
- **Risk (low):** duplicate `cdb_add_test` registrations already exist in `tests/CMakeLists.txt` (the #18 block appears twice); ensure the new line does not collide with an existing target name.
- **Open question (needs decision before "done"):** is the coverage target a *strict delta > 0* (ratchet semantics, recommended) or a specific per-file percentage floor? AC1 currently encodes delta > 0 — confirm no numeric floor is also gated.
- **Open question:** if a testability seam (AC9) is needed, does it require separate maintainer approval beyond the normal gate? (Default: yes — treat any `src/` hunk as security-relevant review.)