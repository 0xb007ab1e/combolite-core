I have what I need. Here is the requirements spec.

---

# Requirements Spec — `cdb_blob.c` Test-Coverage Ratchet (combolite-core, ref #18)

## 1. Problem & business outcome
**Problem.** `src/cdb_blob.c` (streaming + content-addressed blob storage, SHA-256/HMAC integrity, enclave encryption, external-file + dedup paths) is a **critical data-handling path** but has residual uncovered error/edge/branch lines. Under the #18 coverage ratchet, untested fail-closed paths are latent risk: a regression in a corrupt/truncation/overflow guard could ship undetected.

**Outcome (measurable).** Raise C **line coverage of `src/cdb_blob.c` toward 100%** via targeted Unity unit tests, with the #18 ratchet floor moved up and held monotonic. Success metric: post-change `src/cdb_blob.c` line coverage **≥ its pre-change value and strictly higher than the recorded #18 floor** (target 100% lines; ≥90% branch), with **zero production behavior change**.

## 2. Scope & non-goals
**In scope.**
- A **new** test file `tests/test_cdb_blob_ratchet.c` with hermetic Unity tests covering remaining error/edge/branch paths of `cdb_blob.c`.
- A single `cdb_add_test(test_cdb_blob_ratchet)` registration line in `tests/CMakeLists.txt`.
- Explicit negative / abuse-path tests (NULL args, truncated chain, corrupt dedup entry, size/overflow guards, verify-mismatch).

**Non-goals (out of scope).**
- **No production behavior change** in `src/cdb_blob.c` (or any `src/`) — unless a genuine testability/UB seam is unavoidable, which is a **flagged, gated** decision (see §8), not silent.
- No edits to `tests/CMakeLists.txt` beyond the one `cdb_add_test` line(s).
- No changes to other test files, build config, or the ratchet tooling.
- No new public API, no coverage of code outside `cdb_blob.c`.

## 3. Stakeholders & users
- **Consumer/users:** combolite-core maintainers; the CI coverage-ratchet gate (#18).
- **Sign-off:** combolite-core code owner (security-focused review — this is data-integrity/crypto-adjacent code, master §1/§8).
- **Downstream roles:** architect (confirms no seam needed / scopes one if it is), engineer (implements tests), reviewer.

## 4. Functional requirements
Each is independently testable.

- **FR1** — Add new file `tests/test_cdb_blob_ratchet.c`, registered via one `cdb_add_test(...)` line; existing test style/harness (`setUp`/`tearDown`, `TEST_ASSERT_*`, `RUN_TEST`, faultenv fixtures) reused.
- **FR2** — Cover **writer** guard/edge paths: `cdb_blob_write_begin` NULL args; `cdb_blob_write_chunk` unopened-state, `len==0` no-op, `data==NULL` with `len>0`; `cdb_blob_write_end` NULL/`out_ref==NULL`; `cdb_blob_write_abort` NULL/`!is_open`/double-abort.
- **FR3** — Cover **reader** guard/corrupt paths: `cdb_blob_read_begin` NULL args and `first_page==0 && total_len>0`→corrupt; empty-blob verify-mismatch→corrupt; `cdb_blob_read_chunk` NULL/`out_len==NULL`, `cap>0 && dest==NULL`, truncated-chain→corrupt; `CDB_BLOB_NO_VERIFY` opt-out roundtrip; `cdb_blob_read_end` NULL/`!is_open`.
- **FR4** — Cover **size/overflow guard** `cdb_blob_len_within_for_test` both branches (ok and `CDB_E_OVERFLOW`) with runtime `size_max`.
- **FR5** — Cover **external-file** path construction and guards: `cdb_blob_external_path_for_test` NULL args + undersized `cap`→`CDB_E_INVALID_ARG` (exercises hex-encode + path-fit); `cdb_blob_store_external_db` / `cdb_blob_read_external_db` NULL/invalid-arg, not-external-flag, `CDB_E_UNSUPPORTED` (missing env ops), `CDB_E_BUFFER_TOO_SMALL`.
- **FR6** — Cover **free + dedup** guard paths: `cdb_blob_free` NULL + trivial (`first_page==0`/`total_len==0`) returns; `cdb_blob_free_db` / `cdb_blob_write_end_db` NULL args + trivial returns + `blob_dedup_open` catalog-work-absent→`CDB_E_STATE`.
- **FR7** — Every NULL/negative path **asserts the returned `cdb_status`** (not just "doesn't crash"); every local initialized at declaration; every pointer guarded before deref (gate-friction constraints).

## 5. Acceptance criteria (pass/fail oracle per requirement)

AC1: `tests/test_cdb_blob_ratchet.c` exists, compiles clean under `${CDB_WARNINGS}`, and is registered by exactly one added `cdb_add_test(...)` line; `tests/CMakeLists.txt` has **no other diff**. Oracle: `git diff tests/CMakeLists.txt` shows only added `cdb_add_test` line(s); build succeeds; `ctest -R combolite-core:test_cdb_blob_ratchet` runs.

AC2: the suite passes (all `RUN_TEST` green, `UNITY_END()==0`). Oracle: `ctest -R test_cdb_blob_ratchet` exits 0.

AC3: writer guard/edge paths are exercised and each returns its documented status.
    sites: test_blob_writer_guards
    tests: tests/test_cdb_blob_ratchet.c::test_blob_writer_guards

AC4: writer abort is idempotent and NULL/`!is_open`-safe, each returning `CDB_OK`.
    sites: test_blob_abort_guards
    tests: tests/test_cdb_blob_ratchet.c::test_blob_abort_guards

AC5: reader guard + corrupt paths (NULL args, `first_page==0`, truncated chain, bad dest/out_len) each return the documented `CDB_E_INVALID_ARG`/`CDB_E_CORRUPT`.
    sites: test_blob_reader_guards
    tests: tests/test_cdb_blob_ratchet.c::test_blob_reader_guards

AC6: empty-blob verify-mismatch returns `CDB_E_CORRUPT`, and a `CDB_BLOB_NO_VERIFY` roundtrip returns the bytes with `CDB_OK` (both verify branches hit).
    sites: test_blob_read_verify_paths
    tests: tests/test_cdb_blob_ratchet.c::test_blob_read_verify_paths

AC7: `cdb_blob_len_within_for_test` returns `CDB_OK` for `total_len ≤ size_max` and `CDB_E_OVERFLOW` for `total_len > size_max`, including the equality boundary.
    sites: test_blob_len_within_guard
    tests: tests/test_cdb_blob_ratchet.c::test_blob_len_within_guard

AC8: external-path construction + external store/read guards return documented statuses (`CDB_E_INVALID_ARG`, `CDB_E_UNSUPPORTED`, `CDB_E_BUFFER_TOO_SMALL`), including undersized-`cap` path rejection.
    sites: test_blob_external_guards
    tests: tests/test_cdb_blob_ratchet.c::test_blob_external_guards

AC9: free + dedup guard paths (`cdb_blob_free`, `cdb_blob_free_db`, `cdb_blob_write_end_db` NULL/trivial returns; `blob_dedup_open` catalog-absent `CDB_E_STATE`) each return the documented status.
    sites: test_blob_free_dedup_guards
    tests: tests/test_cdb_blob_ratchet.c::test_blob_free_dedup_guards

AC10: **Coverage ratchet** — measured line coverage of `src/cdb_blob.c` after this change is **≥ the pre-change value and > the recorded #18 floor** (target 100% lines, no line regression, ≥90% branch). Oracle: gcov/llvm-cov report for `src/cdb_blob.c` compared against the #18 baseline; ratchet gate PASS.

AC11: **No production behavior change** — `git diff` touches only `tests/test_cdb_blob_ratchet.c` and the `cdb_add_test` line in `tests/CMakeLists.txt`; `src/` diff is empty (unless an approved §8 seam). Oracle: `git diff --name-only` ⊆ {those two paths}.

AC12: **Hermetic & deterministic** — tests use only in-memory faultenv/faultdev fixtures and synthetic deterministic payloads; no network, wall-clock, real filesystem outside the test tmpdir, or production data; order-independent and repeatable. Oracle: suite passes under the sanitizer build and on repeated runs.

AC13: **Gate-friction constraints met** — every local initialized at declaration; every pointer guarded before deref; each NULL/negative case asserts the returned status. Oracle: reviewer checklist + clean warnings build (no uninitialized/maybe-used diagnostics).

## 6. Data classification
- **Test source code / coverage reports** — **internal**. No PII/PHI/cardholder/restricted data.
- **Blob payloads in tests** — **synthetic**, deterministically generated; no production data (master §5 satisfied).
- **Crypto key material in fixtures** (`CDB_TEST_MK`, `CDB_TEST_ENC`, HMAC keys) — **non-secret test vectors**, not real secrets; acceptable in-repo as test fixtures (not covered by the secrets mandate). No real keys introduced.
- Net: no restricted data touched; no new data classification obligations.

## 7. Security, privacy & compliance requirements
- **Adversarial / abuse-path coverage (master §4).** The module is a **trust boundary**: stored pages, external files, and dedup entries are **untrusted input**. Tests MUST assert the **fail-closed contract** — corrupt/tampered/truncated/oversized inputs return a typed error (`CDB_E_CORRUPT`/`CDB_E_OVERFLOW`/`CDB_E_INVALID_ARG`), never a partial result, crash, or silent success. This is the security value of the ratchet.
- **Integrity oracle paths** (SHA-256 vs HMAC enclave hash, verify-by-default vs `NO_VERIFY`) are exercised so a future weakening of verification goes red.
- **No weakening of controls** to gain coverage: do not relax a guard, do not add a bypass seam for convenience (a UB/testability seam is §8-gated).
- **Privacy/compliance:** none in play (no GDPR/HIPAA/PCI/personal data). SOC2 change-management traceability only: requirement → issue (#18) → PR → test → ratchet verdict (master §1/§8, `workflow-issue-tracking`).
- **Threat-model note (flag for design):** no new trust boundary is introduced (test-only). Architect need only confirm that, if a seam is proposed in §8, it does not expand the production attack surface.

## 8. Assumptions, risks & open questions
- **[Assumption]** Remaining uncovered lines are reachable from `cdb_blob.c`'s public + `_for_test` symbols using existing faultenv/faultdev fixtures (no new harness needed). Several external/dedup paths are already partially covered by `test_blob_external.c`/`test_blob_dedup.c`; this increment targets the **residual** lines — the engineer dedups against the actual gcov report.
- **[Risk]** A branch may be unreachable without a production seam (e.g. `page_room==0`, a hash-init failure, or a UB-only path). **Mitigation / gate:** if 100% lines is blocked without a src change, the engineer **calls it out explicitly** and proposes the minimal testability seam as a **gated decision** — not a silent src edit. Falling short of 100% on a genuinely unreachable line is acceptable provided the ratchet floor still rises and the line is justified (master §7 "accepted risk is documented").
- **[Risk]** Truncated-chain and corrupt-dedup fabrication may require precise page/value crafting; if infeasible hermetically, scope that AC to the reachable subset and note it.
- **[Open question — needs decision before "done"]** Is **any** `src/cdb_blob.c` edit permitted for a testability/UB seam, or is the increment strictly test-only (shortfall accepted instead)? Default assumption: **strictly test-only**; a seam requires explicit owner approval (gated).
- **[Open question]** Confirm the exact #18 ratchet floor metric (line-only vs line+branch) and its recorded baseline value, so AC10's oracle compares against the right number.