Spec only.

---

# Requirements Spec — cdb_link.c coverage ratchet (ref #18)

## 1. Problem & business outcome
`src/cdb_link.c` (combolite-core links subsystem) carries uncovered error/edge/branch paths. Untested failure paths are where silent-corruption and fail-open regressions hide. **Outcome:** raise C **line coverage of `src/cdb_link.c` toward 100%** via a new hermetic Unity test file, with **zero regression** in the #18 ratchet floor — measured as the post-change coverage number for `cdb_link.c` being strictly ≥ the recorded ratchet baseline and higher than before this change. Success metric: `cdb_link.c` line-coverage delta ≥ 0 vs. baseline AND > 0 vs. pre-change, gate green.

## 2. Scope & non-goals
**In scope**
- One NEW test file (e.g. `tests/test_cdb_link_ratchet.c`), registered by a single added `cdb_add_test(...)` line.
- Targeted unit tests for remaining error/edge/branch paths in `cdb_link.c`: invalid-arg guards, NaN weight, not-found/exists/state paths, bad-direction/NULL-arg guards, corrupt-row/corrupt-key paths, apply skip paths, cardinality refusals, tombstone/cascade on delete/drop, `CDB_E_UNSUPPORTED`/no-catalog, empty-store short-circuits.
- Explicit negative / abuse-path tests (NULL then ASSERT status; negative/zero/oversize inputs).

**Non-goals (explicitly out)**
- **No behavior change to `src/`** — unless a genuine testability/UB seam is unavoidable; if so it MUST be called out explicitly in the PR as a seam with rationale (and nothing more).
- No edits to `tests/CMakeLists.txt` beyond the added `cdb_add_test` line(s).
- No new coverage of files other than `cdb_link.c` as a goal (incidental is fine).
- No change to other test files, build flags, the ratchet baseline mechanism, or public API.
- No new dependencies, no network, no non-hermetic fixtures.

## 3. Stakeholders & users
- **Owner / sign-off:** combolite-core maintainer (johnannis@fablabfortsmith.org).
- **Consumers:** downstream SDLC gate (#18 coverage ratchet), future maintainers reading the tests as executable documentation of `cdb_link.c` failure semantics.
- **Reviewers:** security-focused review required (data-handling/persistence path).

## 4. Functional requirements
- **FR1** Add a new, hermetic Unity test file covering remaining error/edge/branch paths of `cdb_link.c`, in existing test style.
- **FR2** Register the new file via a single `cdb_add_test` line; no other `tests/CMakeLists.txt` change.
- **FR3** Cover the invalid-argument / guard paths: `cdb_link_define_type` (bad cardinality, bad `on_delete`, bad `enforced`, NULL name, `len==0`, `len>CDB_CATALOG_NAME_MAX`); `cdb_link_scan` NULL guards; `link_list` bad `direction`.
- **FR4** Cover the transaction/state error paths: `tx_ready` (`!in_tx`/`failed` → `CDB_E_STATE`); add/reinforce NaN weight → `CDB_E_INVALID_ARG`; add on live/tombstoned → `CDB_E_EXISTS`; add with dead source/target → `CDB_E_NOT_FOUND`; reinforce/remove of non-live → `CDB_E_NOT_FOUND`; enforced-cardinality refusals → `CDB_E_STATE`.
- **FR5** Cover store-lifecycle short-circuits: `open_store` no-catalog → `CDB_E_UNSUPPORTED`; no store without create → `CDB_E_NOT_FOUND`; `cdb_link_check_delete`/`cdb_link_scan`/`link_list`/`ends_gone` "no links yet" → `CDB_OK`.
- **FR6** Cover apply/recovery and end-gone paths: `cdb_link_apply` skip paths (unparseable, create-on-live/gone, reinforce/unlink of non-live, revive-removed); `cdb_link_on_delete` tombstone, `cdb_link_on_drop` store-wide tombstone, cascade-type erase.
- **FR7** Each new test is hermetic and self-contained (own setUp/tearDown fixtures; no shared mutable state, clock, filesystem, or network reliance); initialize every local at declaration; guard every pointer before deref.
- **FR8** For every NULL/negative path, pass NULL (or the invalid value) then ASSERT the returned `cdb_status`; include explicit negative/abuse-path tests.
- **FR9** If, and only if, a src testability/UB seam is required, it is isolated, minimal, called out, and leaves observable behavior unchanged.

## 5. Acceptance criteria
AC1: `src/cdb_link.c` line coverage after the change is > its pre-change value and ≥ the #18 ratchet baseline; the ratchet gate passes.
AC2: The repository builds and the full test suite (including the new target) passes with zero failures.
AC3: A new test file `tests/test_cdb_link_ratchet.c` exists and is registered by exactly one added `cdb_add_test` line; `tests/CMakeLists.txt` has no other change.
    sites: tests/test_cdb_link_ratchet.c
    tests: ctest -R test_cdb_link_ratchet
AC4: Given no open catalog/transaction preconditions, invalid `cdb_link_define_type` inputs (bad cardinality, bad on_delete, bad enforced, NULL name, len 0, len>max) each return `CDB_E_INVALID_ARG`, asserted per case.
    sites: link_define_type_in
    tests: tests/test_cdb_link_ratchet.c::test_define_type_invalid_args
AC5: `cdb_link_scan` with NULL `db`, NULL `n`, or (NULL `out` with `max>0`) returns `CDB_E_INVALID_ARG`; asserted for each.
    sites: cdb_link_scan
    tests: tests/test_cdb_link_ratchet.c::test_scan_null_guards
AC6: `cdb_link_list` with an out-of-range `direction` returns `CDB_E_INVALID_ARG`.
    sites: link_list_in
    tests: tests/test_cdb_link_ratchet.c::test_list_bad_direction
AC7: `cdb_link_add`/`cdb_link_reinforce` with a NaN weight return `CDB_E_INVALID_ARG`.
    sites: link_add_in, link_reinforce_in
    tests: tests/test_cdb_link_ratchet.c::test_nan_weight_rejected
AC8: `cdb_link_add` on a live pair returns `CDB_E_EXISTS`; on a pair with a dead source or target returns `CDB_E_NOT_FOUND`; asserted separately.
    sites: link_add_in
    tests: tests/test_cdb_link_ratchet.c::test_add_exists_and_dead_end
AC9: `cdb_link_reinforce` and `cdb_link_remove` on a non-live pair return `CDB_E_NOT_FOUND`.
    sites: link_reinforce_in, link_remove_in
    tests: tests/test_cdb_link_ratchet.c::test_reinforce_remove_not_live
AC10: Enforced cardinality (1:1 and 1:N) refuses a second live source/target with `CDB_E_STATE`.
    sites: link_add_in, any_live
    tests: tests/test_cdb_link_ratchet.c::test_enforced_cardinality_refuse
AC11: Link mutation calls on a database with no open transaction or a failed transaction return `CDB_E_STATE`.
    sites: tx_ready
    tests: tests/test_cdb_link_ratchet.c::test_tx_ready_state_errors
AC12: With no link store yet, `cdb_link_check_delete`, `cdb_link_scan`, and `cdb_link_list` return `CDB_OK` with empty results.
    sites: open_store, cdb_link_check_delete, link_scan_in, link_list_in
    tests: tests/test_cdb_link_ratchet.c::test_empty_store_short_circuit
AC13: `cdb_link_apply` skips (returns `CDB_OK` without state change) for an unparseable payload, a create of a live/for-good-gone pair, and a reinforce/unlink of a non-live pair; a create of a removed pair revives it with incremented removal count.
    sites: cdb_link_apply
    tests: tests/test_cdb_link_ratchet.c::test_apply_skip_and_revive
AC14: `cdb_link_on_delete` tombstones links of the deleted entry (gone flag set); `cdb_link_on_drop` tombstones all links of the dropped store; a cascade-on-delete type erases rather than tombstones.
    sites: ends_gone, cdb_link_on_delete, cdb_link_on_drop
    tests: tests/test_cdb_link_ratchet.c::test_on_delete_drop_cascade
AC15: Every new test is hermetic — passes in isolation and in any order, with no network/clock/filesystem dependence and no cross-test shared mutable state.
AC16: Any src change is either absent, or limited to a minimal testability/UB seam explicitly called out in the PR with rationale and no observable behavior change (confirmed by the unchanged existing suite).
    sites: src/cdb_link.c
    tests: ctest (full suite)
AC17: Lint/format/static-analysis gates pass; every local is initialized at declaration and every pointer is guarded before deref in the new file (no new gate findings).

## 6. Data classification
- **Test fixtures / synthetic DB state:** **internal, non-sensitive, synthetic** — no PII/PHI/cardholder/restricted data. In-memory fault-env arenas only.
- **Source under test:** **internal** (library source).
- No real or production data enters tests (master §5; `@rules/topic-testing.md` test-data rule). No secrets in code or fixtures.

## 7. Security, privacy & compliance requirements
- **Abuse/negative paths are first-class (required):** NULL, negative, zero, oversize, NaN, and corrupt-row/corrupt-key inputs are asserted to fail closed with the correct `cdb_status` — these ARE the deliverable, not an extra (`@rules/std-cwe.md` CWE-20/-476/-690; master §4 abuse-path mandate).
- **Fail-closed invariant under test:** error paths must return a typed error status, never proceed, UB, or emit garbage; tests assert the status, not just absence of crash.
- **No new trust boundary** is introduced (test-only change). Flag for design/threat-model review only if FR9's seam is exercised — surface it; the architect decides.
- **Memory safety:** new C test code must be clean under the project's sanitizer/analyzer gates; guard every pointer before deref; no unchecked buffer use (`@rules/lang-cpp.md`).
- **Determinism/hermeticity:** no reliance on wall-clock/network/shared state (`@rules/topic-testing.md`); required for the ratchet gate to be reproducible.
- **Traceability:** change references #18; requirement→AC→new-test→gate-verdict chain preserved (`@rules/workflow-issue-tracking.md`).
- Compliance regime: none beyond the internal SSDLC gate stack (no GDPR/HIPAA/PCI data in play).

## 8. Assumptions, risks & open questions
- **[Assumption]** The #18 ratchet records a per-file (or includes-`cdb_link.c`) baseline the gate compares against; AC1's oracle is that gate. *Confirm the exact baseline granularity before coding.*
- **[Assumption]** `cdb_add_test(<name>)` derives the target/source from the file stem per existing convention (as for `test_graph`); the single added line is sufficient.
- **[Assumption]** The fault-env / fake-accel harness (seen in `test_graph.c`) exposes enough control to drive corrupt-row (`CDB_E_CORRUPT`) and apply-skip paths without src changes.
- **[Risk]** Some branches (e.g. `row_get` `vlen != VAL_LEN` → `CDB_E_CORRUPT`, `scan_at` `CDB_E_BUFFER_TOO_SMALL` → `CDB_E_CORRUPT`) may be unreachable through the public API without a seam → may force FR9. *Mitigation:* call out per-branch; prefer leaving a genuinely-unreachable line uncovered over adding risky src surface. **Decision needed before design:** is 100% required, or "toward 100% with justified unreachable lines"? (Spec assumes the latter — ratchet-up, not absolute 100%.)
- **[Risk]** Enforced-cardinality and apply-revive setups are stateful; non-hermetic fixtures could flake the ratchet. *Mitigation:* per-test fresh fixtures (AC15).
- **[Open question]** If a UB/testability seam is needed, does the owner accept it in this increment, or defer the affected lines to a separate #18 child issue? *Needs a decision at design time; default: defer rather than change behavior.*