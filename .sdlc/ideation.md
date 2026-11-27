# Requirements Spec — #18 coverage ratchet: `src/cdb_pager.c` test increment

## 1. Problem & business outcome
`combolite-core`'s pager (`src/cdb_pager.c`, ~2031 LOC: COW anchor map, append alloc, sequence reservation, free-space list, node cache, commit, compaction, overlay/private mode, write-set ring) carries crash-safety and fail-closed security logic whose error/edge/branch paths are under-exercised. The #18 coverage ratchet forbids regression and drives critical modules toward 100% (master §4).

**Outcome (measurable):** C **line coverage of `src/cdb_pager.c` strictly increases** vs. the pre-change baseline on the #18 ratchet measurement, moving toward 100%, with **zero coverage regression** elsewhere and all gates green. Success = a higher ratchet number for this file, not "a test was added."

## 2. Scope & non-goals
**In:** one NEW hermetic Unity test file `tests/test_cdb_pager_ratchet.c` targeting remaining uncovered error/edge/branch paths in `src/cdb_pager.c`; explicit negative/abuse-path cases; a single `cdb_add_test(test_cdb_pager_ratchet)` registration line.

**Out (non-goals):**
- No production behavior change to `src/cdb_pager.c` **unless** a genuine testability/UB seam is required — then it is minimal, called out explicitly, and justified (see FR4).
- No edit to `tests/CMakeLists.txt` beyond the one `cdb_add_test` line.
- No new public API, no refactor, no reformat of existing code/tests.
- Not targeting coverage of any file other than `src/cdb_pager.c` (incidental coverage is fine, not a goal).
- No new build targets, dependencies, CI workflow, or network/filesystem reliance beyond the existing test harness.

## 3. Stakeholders & users
- **Owner / sign-off:** John Annis (fab-lab-fort-smith).
- **Consumers:** the #18 ratchet gate; downstream SSDLC verification gates; future maintainers of `cdb_pager.c`.
- **Reviewer:** security-focused review (file touches crypto/fail-closed boundaries).

## 4. Functional requirements
- **FR1 — New hermetic test suite, registered.** Add `tests/test_cdb_pager_ratchet.c` (Unity, existing style, `main` runs `UNITY_BEGIN`/`RUN_TEST`/`UNITY_END`) and register it via exactly one `cdb_add_test(test_cdb_pager_ratchet)` line.
- **FR2 — Negative / abuse-path coverage.** Exercise defensive/fail-closed paths: NULL-argument guards, read-only guards, not-found/released states, unsupported-geometry and invalid-arena rejections, and the enclave fail-closed security elevation. For each, pass the bad input (NULL / wrong state) and ASSERT the returned `cdb_status`.
- **FR3 — Edge / branch coverage of remaining paths.** Cover currently-unexecuted branches: private/overlay-mode writes, free-list merge/overlap(double-free)/full/normalize paths, node grow/evict/cache-full, commit/reclaim/compact state guards, and write-set-ring absent/corrupt/publish paths — as needed to raise the ratchet number.
- **FR4 — No unjustified production change.** `src/cdb_pager.c` behavior is unchanged. If a testability/UB seam is unavoidable, it is minimal, isolated, documented inline with rationale, and surfaced to the architect before landing.
- **FR5 — Gate-clean test code.** Every local initialized at declaration; every pointer guarded before deref; synthetic data only; deterministic and hermetic (no network, wall-clock, shared mutable state, or real secrets).
- **FR6 — Traceability.** The test file and registration reference `#18`; the change traces requirement → issue(#18) → PR → test → ratchet verdict.

## 5. Acceptance criteria
AC1: `tests/test_cdb_pager_ratchet.c` compiles clean under the project's strict warnings (`CDB_WARNINGS`) and, when `CDB_SANITIZE` is on, under ASan/UBSan with zero sanitizer findings.
    sites: tests/test_cdb_pager_ratchet.c
    tests: combolite-core:test_cdb_pager_ratchet

AC2: the suite is registered by exactly one added `cdb_add_test(test_cdb_pager_ratchet)` line and runs under ctest as `combolite-core:test_cdb_pager_ratchet`; no other line in `tests/CMakeLists.txt` is changed.
    sites: tests/CMakeLists.txt
    tests: combolite-core:test_cdb_pager_ratchet

AC3: the suite passes (ctest green, Unity exit 0), deterministically across repeated runs with no network/wall-clock/shared-state/order dependence.
    sites: tests/test_cdb_pager_ratchet.c
    tests: combolite-core:test_cdb_pager_ratchet

AC4: NULL/arg-guard public paths are asserted — `cdb_pager_open`/`cdb_pager_create` with NULL `p`/`st`/`cfg`(/`h`) return `CDB_E_INVALID_ARG`; `cdb_pager_read_wsring_region`/`cdb_pager_wsring_publish` with NULL args return `CDB_E_INVALID_ARG`; `cdb_pager_set_crypto(NULL,…)` and `cdb_pager_cache_wipe_domain(NULL,…)` return without crash (ASan-clean).
    sites: tests/test_cdb_pager_ratchet.c
    tests: combolite-core:test_cdb_pager_ratchet

AC5: read-only guards asserted — on a read-only pager, `cdb_pager_alloc`/`cdb_pager_write`/`cdb_pager_free`/`cdb_pager_commit`/`cdb_pager_reclaim_tail`/`cdb_pager_compact`/`cdb_pager_wsring_publish` each return `CDB_E_READ_ONLY`.
    sites: tests/test_cdb_pager_ratchet.c
    tests: combolite-core:test_cdb_pager_ratchet

AC6: not-found / released-state paths asserted — `cdb_pager_read`/`cdb_pager_write`/`cdb_pager_free`/`cdb_pager_lookup` on lid 0 or an unallocated lid return `CDB_E_NOT_FOUND`, and operating on a freed lid returns `CDB_E_NOT_FOUND`.
    sites: tests/test_cdb_pager_ratchet.c
    tests: combolite-core:test_cdb_pager_ratchet

AC7: unsupported/invalid-geometry rejections asserted — a header with non-default page-size fields or page_mode, or a non-CRC32C checksum, yields `CDB_E_UNSUPPORTED`; a missing/undersized arena (or `< MAX_DEPTH+2` node slots) yields `CDB_E_INVALID_ARG`.
    sites: tests/test_cdb_pager_ratchet.c
    tests: combolite-core:test_cdb_pager_ratchet

AC8: fail-closed security boundary covered — an enclave page (domain_id>0) whose AEAD authentication fails surfaces as `CDB_E_SECURITY` (never plaintext), and a missing integrity/domain key on a sealed/enclave path returns `CDB_E_SECURITY` (ADR-002 / #72 CR5).
    sites: tests/test_cdb_pager_ratchet.c
    tests: combolite-core:test_cdb_pager_ratchet

AC9: remaining edge/branch paths covered sufficient to raise the number — e.g. free-list double-free (`CDB_E_CORRUPT`) / full-list (`CDB_E_BUFFER_TOO_SMALL`) / merge / normalize, private-mode write/free, tree grow + node-cache-full (`CDB_E_BUFFER_TOO_SMALL`), and write-set-ring absent (`CDB_E_NOT_FOUND`)/corrupt (`CDB_E_CORRUPT`) paths.
    sites: tests/test_cdb_pager_ratchet.c
    tests: combolite-core:test_cdb_pager_ratchet

AC10: **ratchet oracle** — measured C **line coverage of `src/cdb_pager.c` is strictly greater** than the pre-change baseline on the #18 ratchet run, and no file's coverage regresses; the ratchet gate returns PASS.
    sites: tests/test_cdb_pager_ratchet.c
    tests: combolite-core:test_cdb_pager_ratchet

AC11: `src/cdb_pager.c` has **no diff**; OR, if a testability/UB seam was unavoidable, the diff is minimal, carries an inline rationale comment, is flagged in the PR description, and all pager suites (`test_pager` + existing `*_cov`) still pass unchanged. (Pass/fail: `git diff --stat src/cdb_pager.c` is empty, else the justification + green pager suites are present.)
    sites: src/cdb_pager.c
    tests: combolite-core:test_pager

AC12: test-code hygiene holds — every local initialized at its declaration and every pointer guarded before deref (reviewer checklist pass; sanitizer + strict-warning build clean, i.e. subsumed green of AC1/AC3). *(non-behavioral: review/gate criterion)*

AC13: traceability intact — the new file and registration reference `#18`, and the change links requirement → issue #18 → PR → `combolite-core:test_cdb_pager_ratchet` → ratchet verdict. *(non-behavioral: process/traceability)*

## 6. Data classification
- **Test source & fixtures** (`tests/test_cdb_pager_ratchet.c`, in-memory/synthetic page images, hermetic temp files under `CDB_TEST_TMPDIR`): **public/internal**. No PII/PHI/cardholder/restricted data.
- **Crypto key material used in tests** (AEAD/integrity/domain keys): synthetic, hardcoded **test vectors only** — classified **internal, non-secret**. No real/production key may be embedded (master §1 no-secrets; `workflow-secrets`). These are test inputs, not credentials.
- No production data is read or copied into tests (master §5).

## 7. Security, privacy & compliance requirements
- **Negative/abuse tests are a security requirement** (master §4): NULL, read-only, not-found, unsupported-geometry, double-free, and authentication-failure paths are explicitly exercised, each asserting the returned status (fail-closed).
- **Fail-closed boundary must be proven, not assumed** (AC8): the enclave AEAD trust boundary (on-disk page is attacker-tamperable) elevates auth failure to `CDB_E_SECURITY` and never returns plaintext — this branch is a required abuse-path cover (ADR-002, `std-owasp-llm`-adjacent integrity boundary; `workflow-threat-model` trust boundary = untrusted-storage→pager).
- **No new attack surface:** test-only change; no new public API, endpoint, dependency, or privilege.
- **No secret exposure:** no real keys/secrets in source or VCS; synthetic vectors only; no secret printed in test output.
- **Compliance context:** none newly triggered (no GDPR/HIPAA/PCI scope change). Change-management traceability (AC13) supports the project's SOC2-style evidence chain.

## 8. Assumptions, risks & open questions
- **ASSUMPTION:** the #18 ratchet measures per-file C line coverage of `src/cdb_pager.c` and a strict increase (no regression) is the pass oracle; the harness provides a reproducible baseline. *(Needs confirmation before AC10 is gradable.)*
- **ASSUMPTION:** `combolite_testing` fault-injection helpers (`cdb_faultdev`/`cdb_faultenv`/`cdb_fakeaccel`) are the sanctioned way to drive storage-error branches (`CDB_E_TRUNCATED`→`CDB_E_CORRUPT`, program/sync failures) hermetically. *(Confirm; otherwise some error branches may be unreachable without a seam → AC11.)*
- **RISK (gate friction):** some branches (deep-tree `MAX_DEPTH` overflow, chain-cycle `MAX_CHAIN`, node-cache-all-dirty) may be hard to reach without large/slow setups; **mitigation** — prefer the smallest geometry that forces the branch; accept partial toward-100% rather than behavior changes.
- **RISK (UB seam):** reaching a branch may tempt a production edit; **mitigation** — AC11 forces no-diff-or-justify; escalate any proposed seam to the architect (decision needed before design).
- **RISK (CMakeLists fragility):** the existing `tests/CMakeLists.txt` has a pre-existing malformed/duplicated ratchet-registration region (~lines 234–273); **constraint** — append only the one new `cdb_add_test` line; do not "fix" surrounding lines (out of scope). **OPEN QUESTION:** is correcting that malformed block desired as a separate issue? *(Defer; not this change.)*
- **OPEN QUESTION:** exact name/id the ratchet expects for the new suite — spec assumes `test_cdb_pager_ratchet`; confirm no naming convention (`*_cov`) is required by the gate.