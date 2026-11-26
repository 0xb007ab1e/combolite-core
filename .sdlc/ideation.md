# Requirements Spec — cdb_db.c Coverage Ratchet (#18 increment)

## 1. Problem & business outcome
`src/cdb_db.c` (combolite-core, ~5.7k LOC) is the archive/journal/transaction/recovery heart of the DB, but a share of its **error, edge, and branch paths** are unexercised — exactly the paths that only fire on corruption, malformed input, budget exhaustion, and security failures, where silent regressions are most dangerous. **Outcome:** raise measured C **line + branch** coverage of `src/cdb_db.c` under the existing ratchet (#18), with net-new single-handle-reachable error/abuse paths covered, **no production behavior change**, and the ratchet floor advanced so the gain cannot regress.

**Success metric (not "tests pass"):** post-increment `src/cdb_db.c` line coverage **strictly greater** than the pre-increment baseline recorded by the #18 ratchet, branch coverage **not regressed**, and the ratchet threshold updated to the new floor. Target the remaining **single-coordinator-reachable** uncovered lines toward 100%; the multi-process coordination + heartbeat bodies are a documented reachable-line ceiling (ADR-5, test_db4_cov.c), **out of scope** here.

## 2. Scope & non-goals
**In scope**
- One new hermetic Unity test file (`tests/test_cdb_db_ratchet.c`) targeting uncovered error/edge/branch paths in `src/cdb_db.c`.
- Explicit negative / abuse-path tests (NULL args, negative/corrupt/malformed inputs, budget/security failures), asserting the **returned status**.
- A single `cdb_add_test(test_cdb_db_ratchet)` registration line in `tests/CMakeLists.txt`.

**Non-goals**
- **No `src/` behavior change** — unless a genuine testability/UB seam is required; if so it is **called out explicitly** as its own flagged requirement (FR6) and kept behavior-preserving.
- No edits to `tests/CMakeLists.txt` beyond the one registration line.
- No change to other test files, build flags, or the ratchet tooling itself (beyond the floor value the ratchet records).
- Not attempting the multi-process merge/rebase/collision/heartbeat paths (concurrency ceiling).
- No new third-party deps; no coverage of files other than `src/cdb_db.c` as the increment's target.

## 3. Stakeholders & users
- **Consumers:** combolite-core maintainers; the #18 coverage-ratchet gate; downstream reviewers.
- **Author/owner (attribution):** the requesting engineering role (this run).
- **Sign-off:** combolite-core code reviewer (security-focused, since cdb_db.c handles crypto/recovery boundaries) + the ratchet gate verdict (CI + local `check.sh`).

## 4. Functional requirements
- **FR1** — Add `tests/test_cdb_db_ratchet.c`: a hermetic Unity suite covering currently-uncovered single-handle-reachable error/edge/branch paths in `src/cdb_db.c`.
- **FR2** — Each test is **hermetic & deterministic**: all state in the in-process fault environment (`cdb_faultenv`); no network, no wall-clock, no shared mutable state, no production data.
- **FR3** — Include explicit **negative/abuse-path** tests: for NULL/negative/corrupt inputs, pass the bad value and **ASSERT the returned status** (never dereference a maybe-NULL/maybe-invalid result).
- **FR4** — Register the suite via a single new `cdb_add_test(test_cdb_db_ratchet)` line in `tests/CMakeLists.txt`; no other CMake changes.
- **FR5** — The increment **raises** `src/cdb_db.c` line coverage over the #18 baseline and advances the ratchet floor; branch coverage does not regress.
- **FR6 (flagged)** — Default is **zero `src/` diff**. A production edit is permitted **only** for a genuine testability or undefined-behavior seam, and only if it is behavior-preserving and explicitly justified in the PR/commit; otherwise `src/cdb_db.c` is unchanged.
- **FR7** — Style parity: follow the existing cov-suite conventions (every local initialized at declaration; pointer guarded before deref; fixtures/arenas as in `test_db{2,3,4}_cov.c`); reference #18.

## 5. Acceptance criteria
AC1: `tests/test_cdb_db_ratchet.c` exists, compiles clean under `${CDB_WARNINGS}`, and runs green as ctest `combolite-core:test_cdb_db_ratchet`.
    sites: tests/test_cdb_db_ratchet.c
    tests: combolite-core:test_cdb_db_ratchet

AC2: `tests/CMakeLists.txt` differs from baseline by **exactly one** added line, `cdb_add_test(test_cdb_db_ratchet)`, and nothing else.
    sites: tests/CMakeLists.txt
    tests: combolite-core:test_cdb_db_ratchet

AC3: Given `set_paths` is driven with a base whose directory part is empty (`"/name"`) and with a base long enough to overflow `db->archive`/`workdir`/`coorddir`, When opened, Then each returns `CDB_E_INVALID_ARG` (asserted), covering the invalid-path branches.
    sites: tests/test_cdb_db_ratchet.c::test_set_paths_rejects_bad_base
    tests: combolite-core:test_cdb_db_ratchet

AC4: Given `cdb_db_domain_key_cb` is called with `db==NULL` and with `key_out==NULL`, When invoked, Then it returns `CDB_E_INVALID_ARG` (asserted, no deref); and given a `salt_index` the in-memory table lacks, Then it returns `CDB_E_CORRUPT`.
    sites: tests/test_cdb_db_ratchet.c::test_domain_key_cb_null_and_unknown_salt
    tests: combolite-core:test_cdb_db_ratchet

AC5: Given a corrupt marks/salt entry (wrong value length, or a reserved salt index 0 / `CDB_SALT_INDEX_FILE`), When read via `mark_get` / `load_salts`, Then the corrupt-length and reserved-index branches return `CDB_E_CORRUPT` (asserted).
    sites: tests/test_cdb_db_ratchet.c::test_marks_and_salts_corrupt_paths
    tests: combolite-core:test_cdb_db_ratchet

AC6: Given a transaction whose rollback record does not match preceding data records (`before != data` or `p >= before`) or that exceeds `CDB_TX_MAX_DROPS`, When replayed, Then `collect_drops`/`drops_add` surface `CDB_E_MALFORMED`/`CDB_E_OUT_OF_BUDGET` (asserted).
    sites: tests/test_cdb_db_ratchet.c::test_collect_drops_malformed
    tests: combolite-core:test_cdb_db_ratchet

AC7: Given `cdb_tx_dropped` is called with `db==NULL` and with a db not in a transaction, When invoked, Then it returns `0` without deref (asserted), covering the guard branches.
    sites: tests/test_cdb_db_ratchet.c::test_tx_dropped_guards
    tests: combolite-core:test_cdb_db_ratchet

AC8: Given a commit record under `CDB_SIGN_EVERY_REVISION` with an active identity and a missing/stripped/short/tampered signature, When verified on the read path, Then `verify_commit_sig` returns `CDB_E_SECURITY`; and under a non-signing policy an unsigned commit returns `CDB_OK` (both asserted).
    sites: tests/test_cdb_db_ratchet.c::test_verify_commit_sig_paths
    tests: combolite-core:test_cdb_db_ratchet

AC9: Every local in the new suite is initialized at its declaration and every pointer is guarded before dereference (production-safety gate clean); the suite adds ≥1 explicit negative/abuse test per covered error class.
    sites: tests/test_cdb_db_ratchet.c
    tests: combolite-core:test_cdb_db_ratchet

AC10: `src/cdb_db.c` **line coverage** after the increment is strictly greater than the #18 baseline and **branch coverage is not lower**; the ratchet gate records the raised floor and passes.
    sites: tests/test_cdb_db_ratchet.c
    tests: combolite-core:test_cdb_db_ratchet

AC11: `src/cdb_db.c` has **zero diff** unless FR6 applies; if a seam edit is made, the diff is behavior-preserving and carries an explicit UB/testability justification referencing the seam. (Non-behavioral: reviewer/diff check.)

AC12: The suite is hermetic — no network, no wall-clock dependence, no production data, no reliance on thread/heartbeat hooks — and is order-independent and repeatable (green on repeated runs). (Non-behavioral: inspection + repeated-run check.)

## 6. Data classification
- **Test fixtures / arenas / synthetic journal & salt bytes** — **public / internal**; wholly synthetic, generated in-process. No real data.
- **No PII / PHI / cardholder / restricted data** touched. Crypto material exercised (session salts, derived subkeys, commit signatures, enclave keys) is **synthetic test key material** — **confidential by convention**, must not be logged or persisted outside the fault environment, and forces no retention obligation (ephemeral, in-process). No real keys, no secrets committed (master §5, `std-privacy`).

## 7. Security, privacy & compliance requirements
- **Abuse/misuse cases are first-class:** the suite's purpose includes negative/abuse-path proof — NULL args, corrupt-length values, malformed rollbacks, reserved salt indices, stripped/forged signatures — each asserting a **fail-closed** status (`CDB_E_INVALID_ARG` / `CDB_E_CORRUPT` / `CDB_E_MALFORMED` / `CDB_E_SECURITY` / `CDB_E_OUT_OF_BUDGET`), never a crash or success.
- **No weakening of production security posture:** tests must not relax, bypass, or stub the signing/crypto checks in `src/`; they drive them through the public/testable surface.
- **Trust boundaries to (re)confirm in review, not re-model here:** untrusted-journal → `read_record`/`scan_next` decrypt+verify boundary; signed-commit verification (`verify_commit_sig`, spec 12.5); salt-table/domain-key callback. These are existing boundaries; this increment **exercises** them. No new trust boundary is introduced (no threat-model change required; flag only).
- **No secrets in VCS / logs:** synthetic keys only; nothing printed to stdout beyond Unity's own pass/fail (master §1, `workflow-secrets`).
- **Regulatory regime:** none directly in play (library-internal test code). Change-management traceability (requirement → #18 → PR → test → gate verdict) retained per `workflow-issue-tracking` / `std-soc2`.

## 8. Assumptions, risks & open questions
- **Assumption (A1):** the #18 ratchet records a per-file `src/cdb_db.c` baseline and will accept a raised floor in the same gate run — *verify against the ratchet tooling before claiming AC10.*
- **Assumption (A2):** the listed static functions (`set_paths`, `cdb_db_domain_key_cb`, `mark_get`, `load_salts`, `collect_drops`/`drops_add`, `cdb_tx_dropped`, `verify_commit_sig`) have uncovered branches reachable from a single handle via `cdb_faultenv`. *The engineer confirms reachability from the coverage report; some named ACs may shift to adjacent uncovered paths if a target is already covered — the set, not each exact function, is the contract.*
- **Risk (R1):** a targeted error path proves **not** single-handle reachable (needs a second live coordinator/heartbeat thread) → it joins the documented ceiling (ADR-5) and is dropped from scope, not forced via non-hermetic machinery. **Decision needed before design** only if AC10's floor target can't be met without such a path.
- **Risk (R2):** reaching a branch requires a production testability/UB seam (FR6/AC11). **Open question (Q1):** is any `src/` seam anticipated, and does the reviewer pre-approve the seam category (e.g. extern-ing a static for test, or a trampoline like `pager_coord_guard`)? Default answer: **no src change**; escalate if a seam is truly required.
- **Open question (Q2):** exact ctest/Unity nodeid convention for the behavioral gate on C tests — confirm the gate accepts `combolite-core:test_cdb_db_ratchet` (ctest name) as the test identifier in place of a pytest nodeid.