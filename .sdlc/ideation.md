# Requirements Spec — Coverage Ratchet Increment: `src/cdb_audit.c` (ref #18)

## 1. Problem & business outcome
`combolite-core`'s audit series is a tamper-evidence security control (hash-chained, optionally ECDSA-signed audit records; spec 10.6/10.7/12.7). Residual uncovered error/edge/branch paths in `src/cdb_audit.c` are untested fail-closed guards — exactly the code that must hold under corrupt/hostile on-disk input, and exactly where a silent regression would be invisible. 

**Outcome (measurable):** C **line coverage of `src/cdb_audit.c` rises toward 100%** vs. the pre-change baseline, with the increment ratcheting the #18 floor upward and **no coverage regression** on any file. Success = a higher committed coverage number for this translation unit, achieved with **zero `src/` behavior change**.

## 2. Scope & non-goals
**In scope**
- A **new** hermetic Unity test file (`tests/test_cdb_audit_ratchet.c`) adding targeted unit tests for the remaining uncovered error/edge/branch paths of `src/cdb_audit.c`.
- Registration via a single (or few) `cdb_add_test(...)` line(s) in `tests/CMakeLists.txt`.
- Explicit negative / abuse-path tests that assert the **fail-closed outcome** (`*valid==0`, `CDB_E_CORRUPT`, or an error status), not mere line execution.

**Non-goals (explicit)**
- **No behavior change to any `src/` file.** A source edit is permitted *only* if a genuine testability/UB seam is unavoidable, and must be called out as its own flagged requirement (see FR7); default is none.
- No edits to `tests/CMakeLists.txt` beyond the `cdb_add_test` line(s).
- No new coverage of paths already exercised elsewhere — specifically the **signing/signature-verify** branches (identity-dependent; covered by `test_audit_revision_f2` / `test_commit_sig_verify` / `test_doc_principal_sig_f40`) and the **baton-granted** append path (covered by `test_audit_baton_f3` / `test_audit_serialize_f4`) are **out of scope** for this increment.
- No `crypto`-fault seam to reach `compute_audit_hash` init/update/final error returns (would require a src seam → excluded; see Open Questions).
- No new runtime dependencies, no network, no wall-clock, no shared mutable state.

## 3. Stakeholders & users
- **Consumer:** combolite-core maintainers; the CI coverage-ratchet gate (#18).
- **Author:** test engineer (this drive).
- **Sign-off:** repo owner / reviewer (security-relevant file → security-focused review per code-review rule).

## 4. Functional requirements
- **FR1 — Invalid signature-trailer length is rejected.** A crafted audit record whose total length yields a trailer `sig_len` that is neither `0` nor `CDB_SIGNATURE_SIZE` drives the `cdb_audit_verify` trailer-length guard to a fail-closed verdict.
- **FR2 — Query payload-buffer capacity exhaustion.** `cdb_audit_query` run with a `payload_buf` too small to hold every matched event's payload copies early payloads and leaves `ev->payload == NULL` for events that would overflow `payload_cap`, while still counting them.
- **FR3 — Reload-head skips malformed records.** `audit_reload_head` iterating a series containing a record that is not a well-formed audit record (`klen != 16` and/or `vlen < AUDIT_HDR_LEN`) skips it without advancing the in-memory head, exercising the false branch of the head-update guard.
- **FR4 — Reload-head / scan I/O-fault propagation.** A device fault armed so the audit index seek/next fails during head reload (via the entry points) propagates a non-`CDB_OK` status rather than reporting success.
- **FR5 — Remaining craftable edge branches.** Any further untested *craftable* error/edge/branch paths in `cdb_audit_log` / `cdb_audit_verify` / `cdb_audit_query` reachable without identity, coordinator, or crypto seams are covered with an asserted outcome.
- **FR6 — Registration & hermeticity.** The new file is registered via `cdb_add_test`, builds, and runs green under the existing test harness with no network/clock/shared-state dependence and existing-style fixtures (faultenv db, tmp arena).
- **FR7 — Seam call-out (conditional).** If and only if a path is unreachable without a testability/UB seam, that seam is surfaced as an explicit, reviewed requirement before any `src/` edit; absent such call-out, `src/` is unchanged.

## 5. Acceptance criteria

AC1: A crafted record with a trailer length ∉ {0, `CDB_SIGNATURE_SIZE`} makes `cdb_audit_verify` return `CDB_OK` with `*valid == 0` (fail-closed, not an accept and not a crash).
    sites: tests/test_cdb_audit_ratchet.c::test_audit_bad_sig_trailer_len
    tests: tests/test_cdb_audit_ratchet.c::test_audit_bad_sig_trailer_len

AC2: `cdb_audit_query` with `payload_buf` sized to hold fewer than all matched payloads returns `CDB_OK`, `*count` equals the number of in-range events, early events have non-NULL `payload`, and at least one overflowing event has `payload == NULL` with its `payload_len` still reported.
    sites: tests/test_cdb_audit_ratchet.c::test_audit_query_payload_cap_exceeded
    tests: tests/test_cdb_audit_ratchet.c::test_audit_query_payload_cap_exceeded

AC3: After a malformed record (`klen != 16` or `vlen < AUDIT_HDR_LEN`) is placed in the series, a forced re-init + `cdb_audit_log` of a new event succeeds and the series still verifies (`*valid == 1`), proving the reload-head skip branch leaves the chain head intact.
    sites: tests/test_cdb_audit_ratchet.c::test_audit_reload_skips_malformed
    tests: tests/test_cdb_audit_ratchet.c::test_audit_reload_skips_malformed

AC4: With a device fault armed so the audit index scan fails, `cdb_audit_verify` and `cdb_audit_query` (after `db.audit_initialized = 0`) each return a status `!= CDB_OK`.
    sites: tests/test_cdb_audit_ratchet.c::test_audit_reload_scan_fault
    tests: tests/test_cdb_audit_ratchet.c::test_audit_reload_scan_fault

AC5: Each remaining targeted branch under FR5 has a test asserting a specific status/`*valid`/`*count` outcome (no assertion-free "line-touch" test); every new test passes `NULL`/negative/abuse inputs where applicable and ASSERTs the returned status.
    sites: tests/test_cdb_audit_ratchet.c
    tests: tests/test_cdb_audit_ratchet.c

AC6: Measured C **line coverage of `src/cdb_audit.c` is strictly greater** than the pre-change baseline for the same file, and total/other-file coverage does not regress. *(non-behavioral — coverage-gate oracle)*

AC7: `git diff` shows **no change under `src/`** (and no change to `tests/CMakeLists.txt` other than added `cdb_add_test` line(s)); any exception is an explicitly-labeled FR7 seam approved in review. *(non-behavioral — diff-scope oracle)*

AC8: The new test is registered via `cdb_add_test`, the full suite builds and passes, and the new tests are hermetic (no network, no wall-clock, no shared mutable state; existing faultenv/tmp-arena style). *(non-behavioral — build/CI-gate oracle)*

AC9: Every local variable in the new test file is initialized at declaration and every pointer is guarded before dereference (lint/gate-friction avoidance). *(non-behavioral — static-analysis/lint oracle)*

AC10: Each new test and the file header reference **#18** and cite the audit spec sections (10.6/10.7/12.7) in a doc comment, per repo test style. *(non-behavioral — docs/convention oracle)*

## 6. Data classification
- **Test source & crafted audit records:** synthetic fixtures — **public/internal**; no real data.
- **Audit records themselves** (the subsystem under test) are tamper-evidence/integrity artifacts; the chain hash and optional signature are integrity data, not secrets. Tests use **synthetic** keys/payloads only.
- **No PII / PHI / cardholder / restricted data** is touched, stored, or logged. No production data in tests (mandate §5).

## 7. Security, privacy & compliance requirements
- **Abuse/misuse cases are first-class:** the verifier parses **untrusted on-disk bytes** (corrupt/short/length-mismatched/wrong-trailer/broken-link records). Trust boundary = *stored record bytes → verifier/parser*. Every negative test must assert the **fail-closed** outcome (`*valid==0` / `CDB_E_CORRUPT` / error status), proving the guard rejects rather than accepts — this is the anti-"coverage-theater" requirement.
- **No secrets** in test code or fixtures; no credentials, no real keys.
- **Determinism/hermeticity** is a security property here (reproducible evidence): no RNG/clock/network reliance; crafted records use the engine's own layout/offsets.
- **Trust-boundary note for the architect/threat-model (flag only):** no *new* trust boundary is introduced — this is test-only. The existing audit-record parse boundary is the one these tests harden; surface it to design as "already modeled, now better covered."
- **Compliance:** no regulatory regime (GDPR/HIPAA/PCI) in play; this is library test code.

## 8. Assumptions, risks & open questions
- **Assumption (traceability mapping):** this is a **test-only** increment, so each behavioral AC's `sites:` names the **new test function** (the code the change actually touches) rather than a `src/` function — there is deliberately no `src/` diff. The `src/cdb_audit.c` branch each test targets is named in the AC prose. Architect/engineer refine final test-function names and the exact craft steps.
- **Assumption:** `test_audit_cov.c` already covers arg guards, empty/no-catalog, root-split, ranges, short-record, payload-len-mismatch, broken-prev-link, valid-chain, I/O faults, and create-fault; this increment adds only the *residual* craftable branches (FR1–FR5).
- **Risk:** a targeted branch turns out already-covered → AC6 (coverage delta) still governs; drop redundant tests rather than pad. **Rate up** if unsure whether a branch is a security guard — prefer covering it.
- **Risk:** the coverage tool counts the signing/baton/crypto-error branches as uncovered. **Decision needed before design:** are those accepted as out-of-scope for this file's ratchet (covered in other TUs / untestable without a seam), or does #18 demand 100% on this TU? If 100% is demanded, FR7 seam call-out and/or identity+coordinator fixtures are required — **escalate before implementing**.
- **Open question:** `compute_audit_hash` crypto init/update/final error returns are unreachable without a crypto-fault seam (a `src/` change). Per non-goals this is excluded; confirm the ratchet target tolerates these lines remaining uncovered, else approve an FR7 seam.
- **Open question:** exact pre-change baseline line-coverage % for `src/cdb_audit.c` (to make AC6 a concrete number) — supply from the current #18 ratchet record.