# Requirements Spec — cdb_page.c Coverage Ratchet Increment (refs #18)

## 1. Problem & business outcome
`src/cdb_page.c` (combolite-core page header/trailer seal/open codec — the integrity & at-rest-encryption boundary for every page) has uncovered error/edge/branch paths. The #18 coverage ratchet forbids regression and drives C line coverage toward 100%; several fail-closed paths (bad args, NULL keys, malformed/downgraded/tampered pages, narrow-format overflow, reserved-byte violations) are currently unproven by tests, so a regression in those security-relevant branches could ship undetected.

**Outcome (measurable):** C line coverage of `src/cdb_page.c` increases vs. the pre-change baseline toward 100%, with every newly covered line a deliberate, asserted path — no coverage regression anywhere (#18 ratchet holds), and the full suite stays green under the existing sanitizer/gate build.

## 2. Scope & non-goals
**In scope**
- One NEW hermetic Unity test file `tests/test_cdb_page_ratchet.c` targeting the uncovered/under-covered paths in `cdb_page.c`.
- A single `cdb_add_test(test_cdb_page_ratchet)` line appended to `tests/CMakeLists.txt`.
- Negative/abuse-path tests (NULL pointers, invalid enums, crafted-malformed pages) asserting returned `cdb_status`.

**Non-goals**
- No change to `src/cdb_page.c` behavior (see AC on the testability-seam exception).
- No edit to `tests/CMakeLists.txt` beyond the single registration line(s).
- No edit to existing test files (`tests/test_page.c` etc.).
- No new coverage target for any file other than `cdb_page.c`.
- No benchmark/stress/integration work; no public-API additions.

## 3. Stakeholders & users
- **Users:** combolite-core maintainers; the CI coverage-ratchet gate (#18).
- **Author/attribution:** johnannis@fablabfortsmith.org.
- **Sign-off:** architect (confirms no src seam needed / approves any seam), then the #18 ratchet gate verdict + security-focused reviewer (crypto/integrity paths).

## 4. Functional requirements
Each exercises a presently-uncovered or under-covered path via the public `cdb_page_*` API with synthetic inputs.

- **FR1** — Cover invalid/unknown `cdb_page_format` default returns in `cdb_page_header_size`, `cdb_page_slot_size`, and the `header_size==0` branch of `cdb_page_capacity`.
- **FR2** — Cover `check_args` / `cdb_page_peek` invalid-`order` rejection and the too-small-`page_size` (`page_size <= overhead`) capacity-zero branch.
- **FR3** — Cover `cdb_page_peek` marker-mismatch (`CDB_E_CORRUPT`) and the full-format reserved-byte violations: `page[7] != 0` and nonzero trailing reserved header bytes (`CDB_E_MALFORMED`).
- **FR4** — Cover `cdb_page_peek` disk-length malformations: `disk_len < ssize` and `disk_len - ssize > capacity` (`CDB_E_MALFORMED`).
- **FR5** — Cover NULL-key fail-closed paths: `cdb_page_seal_crypto` encrypted & tamper-evident with `key==NULL` (`CDB_E_INVALID_ARG`); `cdb_page_open_crypto` encrypted & tamper-evident with `key==NULL` (`CDB_E_SECURITY`).
- **FR6** — Cover `cdb_page_open_crypto` encrypted-page-with-nonzero-header-store malformation (`CDB_E_MALFORMED`) and the CRC trailer-padding-nonzero branch (`CDB_E_MALFORMED`).
- **FR7** — Cover remaining narrow-format overflow sub-conditions in `cdb_page_seal_crypto` not already hit (compact `extent_pos > UINT8_MAX`, `key_version`/`disk_len`/`domain_id` width overflow; full-format `disk_len > 4 bytes`).
- **FR8** — Cover the `protection()` compact + `CDB_PAGE_FLAG_TAMPER_EVIDENT` refusal branch (`CDB_E_UNSUPPORTED`) distinct from the compact-encrypted branch.
- **FR9** — If (and only if) a line is genuinely unreachable through the public API without a source change, do NOT alter behavior to force it: document it as justified-residual and surface a minimal testability/UB seam proposal to the architect for decision.

## 5. Acceptance criteria
Test-only increment: the implementing **site** is the new test code the diff adds; the **test** is that same Unity case run under ctest (`combolite-core:test_cdb_page_ratchet`). Status-asserting ACs are behavioral (oracle = returned `cdb_status`); the coverage-delta and build-hygiene ACs are process oracles.

AC1: Invalid-format default paths return 0 and are asserted (`header_size`, `slot_size`, `capacity` with an out-of-range format value).
    sites: tests/test_cdb_page_ratchet.c::test_invalid_format_sizes
    tests: combolite-core:test_cdb_page_ratchet

AC2: Invalid `cdb_byte_order` and too-small `page_size` return `CDB_E_INVALID_ARG` (seal/peek), asserted.
    sites: tests/test_cdb_page_ratchet.c::test_bad_order_and_tiny_page
    tests: combolite-core:test_cdb_page_ratchet

AC3: A page with a wrong marker returns `CDB_E_CORRUPT`; a full-format page with `page[7]!=0` or a nonzero trailing reserved header byte returns `CDB_E_MALFORMED`.
    sites: tests/test_cdb_page_ratchet.c::test_peek_marker_and_reserved
    tests: combolite-core:test_cdb_page_ratchet

AC4: A crafted `disk_len` below the slot size, and one whose payload exceeds capacity, each return `CDB_E_MALFORMED` from peek/open.
    sites: tests/test_cdb_page_ratchet.c::test_peek_disk_len_malformed
    tests: combolite-core:test_cdb_page_ratchet

AC5: `cdb_page_seal_crypto` with `key==NULL` returns `CDB_E_INVALID_ARG` for both an encrypted page and a tamper-evident page (pass NULL, then ASSERT the status).
    sites: tests/test_cdb_page_ratchet.c::test_seal_null_key
    tests: combolite-core:test_cdb_page_ratchet

AC6: `cdb_page_open_crypto` with `key==NULL` returns `CDB_E_SECURITY` for both an encrypted and a tamper-evident page (pass NULL, then ASSERT the status).
    sites: tests/test_cdb_page_ratchet.c::test_open_null_key
    tests: combolite-core:test_cdb_page_ratchet

AC7: An encrypted page whose header store field is nonzero returns `CDB_E_MALFORMED`; a public (CRC) page with a nonzero trailer-padding byte (CRC recomputed) returns `CDB_E_MALFORMED`.
    sites: tests/test_cdb_page_ratchet.c::test_open_encrypted_store_and_crc_padding
    tests: combolite-core:test_cdb_page_ratchet

AC8: Narrow-format width overflows not already covered each return `CDB_E_OVERFLOW` (compact `extent_pos`, `key_version`, `disk_len`, `domain_id`; full `disk_len`).
    sites: tests/test_cdb_page_ratchet.c::test_narrow_overflow_fields
    tests: combolite-core:test_cdb_page_ratchet

AC9: A compact page with `CDB_PAGE_FLAG_TAMPER_EVIDENT` (no encryption) is refused with `CDB_E_UNSUPPORTED`.
    sites: tests/test_cdb_page_ratchet.c::test_compact_tamper_evident_refused
    tests: combolite-core:test_cdb_page_ratchet

AC10: C line coverage of `src/cdb_page.c` is strictly greater than the pre-change baseline and no file's coverage regresses (#18 ratchet gate PASS).

AC11: `src/cdb_page.c` has zero behavioral diff; if any residual uncovered line remains, it is listed with a one-line justification (unreachable-via-public-API) and, where a seam is proposed, the proposal is recorded for architect decision rather than applied.

AC12: Build/gate hygiene holds — new file compiles clean under `${CDB_WARNINGS}` and sanitizers; every local initialized at declaration; every pointer guarded before deref; tests are hermetic (no file/network/clock/shared-state); `setUp`/`tearDown` and a `main` with `UNITY_BEGIN`/`UNITY_END` following existing `test_page.c` style; all cases pass under ctest.

AC13: The only change to `tests/CMakeLists.txt` is the appended `cdb_add_test(test_cdb_page_ratchet)` registration line(s); no other lines modified.

## 6. Data classification
- **Source + test code:** public/internal (OSS repo). No PII/PHI/cardholder data.
- **Test fixtures (keys, payloads, page buffers):** synthetic, in-memory, non-secret (`memset` constant keys as in existing `test_page.c`) — **internal**, not real secrets; acceptable as test data (master §5; keys are fixtures, not credentials).
- **Code under test touches at-rest-encryption/integrity paths** (AEAD/HMAC/CRC over page bytes); tests must not introduce real key material or persist any buffer. No production data in tests.

## 7. Security, privacy & compliance requirements
- **Fail-closed is the property under test:** the increment proves NULL/invalid/malformed/downgraded/tampered inputs return the correct error status and never yield silent plaintext or a success — directly covering the integrity/encryption trust boundary of the page codec (OWASP A02/A08; `std-cwe` CWE-20/-252/-476 negative paths).
- **Abuse-path requirement:** explicit negative tests per the idea — pass NULL then ASSERT; craft malformed on-disk bytes (recomputing CRC where needed so the malformation, not the checksum, is what's asserted).
- **No new attack surface:** test-only; no `src` behavior change (AC11). Any proposed testability/UB seam is surfaced to the architect, not self-approved (gated).
- **Trust boundary to (re)confirm in design/review:** the page seal/open boundary between untrusted on-disk bytes and decoded `cdb_page_header` — the new malformed/tamper/downgrade cases are its abuse-case tests (`workflow-threat-model`). No regulatory regime in play.
- **No secrets committed;** synthetic keys only; nothing logged.

## 8. Assumptions, risks & open questions
- **ASSUMPTION:** uncovered default/`return 0` branches for an unknown `cdb_page_format` are reachable by casting an out-of-range value `(cdb_page_format)` — defined for a switch within the enum's underlying integer range. **RISK:** a UBSan "load of invalid enum value" finding; if it fires, that line is the FR9 justified-residual, not a forced path. **OPEN:** architect to confirm the project's UBSan policy on invalid-enum loads.
- **ASSUMPTION:** `cdb_aead_*` failure returns (seal/open `s != CDB_OK` after a valid key) are not deterministically triggerable without a fault seam; treated as justified-residual under FR9 unless an existing fault-injection hook (`combolite_testing`) makes them reachable. **OPEN:** is there a supported hook to force an AEAD failure hermetically?
- **RISK:** baseline coverage already near 100% on some functions — AC10 only requires strict improvement over baseline, not an absolute 100%, so a small genuine residual (AC11) does not fail the gate.
- **OPEN:** confirm the exact `cdb_add_test` placement (append under an existing `#18` ratchet comment block) so the single-line-edit constraint (AC13) is unambiguous for review.
- **RISK:** two duplicate `#18 coverage ratchet` registration blocks already exist in `tests/CMakeLists.txt`; appending once at the end is sufficient — do not attempt to de-duplicate (out of scope, would exceed the single-line constraint).