# Requirements Spec — combolite-core test-coverage ratchet: `src/cdb_catalog.c` (refs #18)

## 1. Problem & business outcome
**Problem.** `src/cdb_catalog.c` (the database's self-description: stores, link types, schema history, field dictionary, mirrored-body redundancy) has C line-coverage gaps on its error/edge/branch paths. Several public entry points (link types, pool staging, vector/full-text settings, field rename) and internal corrupt-record/fallback branches are exercised weakly or not at all by `tests/test_catalog.c`. Untested parsers of untrusted on-disk records are a latent correctness/safety risk.

**Outcome (measurable).** Raise C **line** coverage of `src/cdb_catalog.c` toward 100% under the #18 ratchet, with coverage **not regressing** the #18 baseline, by adding a new hermetic Unity test file — **without src behavior change** (any genuine testability/UB seam is called out and justified, never a silent relaxation). Success metric: line-coverage delta for `src/cdb_catalog.c` is strictly ≥ the #18 ratchet floor and moves measurably toward 100%; CI gate stays green.

## 2. Scope & non-goals
**In scope**
- One new test file `tests/test_cdb_catalog_ratchet.c`, registered by **one** `cdb_add_test(...)` line.
- Targeted Unity unit tests covering remaining error/edge/branch/abuse paths of `src/cdb_catalog.c`.
- Explicit negative / NULL / abuse-path tests (pass NULL / out-of-range, assert returned status).

**Out of scope / non-goals**
- **No `src/` behavior change** unless a genuine testability/UB seam is required — if so, it is surfaced as an open question (§8) for the architect, not made silently.
- **No edits to `tests/CMakeLists.txt` beyond the added `cdb_add_test` line(s).**
- No changes to other test files, build flags, or the coverage harness/ratchet threshold itself.
- No new public API, no refactor, no formatting churn of existing files.
- 100% is the *direction*, not a contractual floor — unreachable/defensive lines may remain; the gate is "ratchet does not regress + measurable rise."

## 3. Stakeholders & users
- **Consumers of the spec:** architect (confirms no-src-change seam decisions), engineer (writes tests), QA/coverage gate.
- **Sign-off:** repo owner (john.annis@fablabfortsmith.org) / #18 ratchet gate verdict.
- **Beneficiaries:** combolite-core maintainers (regression safety on catalog parsing & redundancy logic).

## 4. Functional requirements & 5. Acceptance criteria
Each AC has a stable id. Behavioral ACs carry `sites:`/`tests:` sub-lines (the change's diff lands in the new test file; the named src symbol is the coverage subject the test must drive). Non-behavioral (process/gate/docs) ACs omit the sub-lines.

**FR1 — New registered, hermetic test file (existing style).**
AC1: A new file `tests/test_cdb_catalog_ratchet.c` exists, is registered via exactly one added `cdb_add_test(test_cdb_catalog_ratchet)` line in `tests/CMakeLists.txt`, and no other line of `tests/CMakeLists.txt` is changed.
AC2: The new suite is hermetic — uses the in-memory `cdb_faultdev`/`cdb_pager` fixture pattern of `tests/test_catalog.c`, no filesystem/network/wall-clock/shared-mutable state, deterministic across runs.
AC3: Every local in the new file is initialized at its declaration; every pointer is guarded before deref; the suite builds clean under the project's existing warning/gate flags (no new warnings).

**FR2 — Link-type lifecycle coverage (`create`/`find`/`get` + edges).**
AC4: Creating a link type, finding it by name, and getting it by ID round-trips all fields (id, name, cardinality, enforced, on_delete); a duplicate name returns `CDB_E_EXISTS`.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_create_link_type, cdb_catalog_find_link_type
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_link_type_roundtrip
AC5: `cdb_catalog_get_link_type` on an ID that names a store returns `CDB_E_NOT_FOUND`; on an unknown ID returns `CDB_E_NOT_FOUND`.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_get_link_type
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_link_type_kind_mismatch

**FR3 — Pool / entry staging coverage (no-commit paths).**
AC6: `cdb_catalog_stage_pool` records head_root/rev_root/next_entry_id, clamps a lower `next_entry_id` up to the stored value, returns `CDB_OK` as a no-op when nothing changes, and its effect is durable after the caller's next commit + reopen.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_stage_pool
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_stage_pool
AC7: `cdb_catalog_stage_next_entry` advances `next_entry_id`, is a no-op (`CDB_OK`) when the value is unchanged/lower, and the staged value survives reopen after a commit.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_stage_next_entry
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_stage_next_entry

**FR4 — Vector / full-text settings coverage incl. invalid-arg & dropped paths.**
AC8: `cdb_catalog_set_vector` persists settings and round-trips via `get_store`; rejects `NULL` settings, `len==0`, and `len > CDB_CATALOG_SETTINGS_MAX` with `CDB_E_INVALID_ARG`; returns `CDB_E_NOT_FOUND` for a dropped store.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_set_vector
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_set_vector
AC9: `cdb_catalog_set_full_text` persists settings, clears when `len==0`, rejects `settings==NULL && len>0` and `len > CDB_CATALOG_FULL_TEXT_MAX` with `CDB_E_INVALID_ARG`, and returns `CDB_E_NOT_FOUND` for a dropped store.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_set_full_text
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_set_full_text
AC10: `cdb_catalog_create_store_ex` with a non-empty `vector` persists it (round-trips via `get_store`); rejects `vector==NULL && vector_len>0` and `vector_len > CDB_CATALOG_SETTINGS_MAX` with `CDB_E_INVALID_ARG`.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_create_store_ex
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_create_store_ex_vector

**FR5 — Field rename / lookup coverage incl. NULL/abuse.**
AC11: `cdb_catalog_field_rename` to a free name moves both directions; renaming to a name already held by another field returns `CDB_E_EXISTS`; renaming to the field's own current name returns `CDB_OK`; `name==NULL` frees the forward name (subsequent `field_id` hands out a new ID) while the reverse lookup still yields the old name.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_field_rename
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_field_rename
AC12: `cdb_catalog_field_lookup` returns `CDB_E_INVALID_ARG` when any of `cat`, `name`, `field_id`, `found` is `NULL`, and sets `*found=0` with `CDB_OK` for an absent name.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_field_lookup
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_field_lookup_guards

**FR6 — Open / create argument-validation & reserved-name edges.**
AC13: `cdb_catalog_open` returns `CDB_E_INVALID_ARG` when any of `cat`, `p`, `work`, `page` is `NULL`.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_open
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_open_null_guards
AC14: Reserved-name policy on create is enforced: a non-`$` name with `CDB_MODEL_LINK`, and a `$`-prefixed name with a non-LINK model, each return `CDB_E_INVALID_ARG`; a model below `CDB_MODEL_RELATIONAL` or above `CDB_MODEL_LINK` returns `CDB_E_INVALID_ARG`.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_create_store_ex
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_reserved_name_edges

**FR7 — Schema add/get edge paths.**
AC15: `cdb_catalog_get_schema` with a too-small `cap` returns `CDB_E_BUFFER_TOO_SMALL` and sets `*len` to the required size; an unknown version returns `CDB_E_NOT_FOUND`.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_get_schema
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_get_schema_buffer
AC16: `cdb_catalog_add_schema` rejects `schema==NULL && len>0` and `len > page capacity` with `CDB_E_INVALID_ARG`, and returns `CDB_E_NOT_FOUND` for a dropped store.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_add_schema
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_add_schema_edges

**FR8 — Corrupt-record / redundancy-fallback branches (fault-injected, abuse path).**
AC17: With a store/link record's primary page bit-flipped, `get_store`/`get_link_type` still succeed by reading the second record copy (the `read_record` second-copy branch is exercised); with both copies damaged the call returns `CDB_E_CORRUPT`, never a crash or silent garbage (fail-closed).
    sites: tests/test_cdb_catalog_ratchet.c, read_record, decode_store
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_record_corrupt_fallback
AC18: The object-ID counter recovery branch in `cdb_catalog_open` (body-held `KEY_NEXT_ID` greater than the root-slot counter raises `next_object_id`) is exercised, and no ID is reused after falling back to an older root slot.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_open
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_next_id_recovery

**FR9 — Rename edge branches.**
AC19: `cdb_catalog_rename_store` to the store's own current name is a `CDB_OK` no-op; renaming a dropped store returns `CDB_E_NOT_FOUND`; an invalid new name (fails `check_name`) returns `CDB_E_INVALID_ARG`.
    sites: tests/test_cdb_catalog_ratchet.c, cdb_catalog_rename_store
    tests: tests/test_cdb_catalog_ratchet.c::test_cat_ratchet_rename_edges

**FR10 — Coverage ratchet (gate, non-behavioral).**
AC20: Measured C **line** coverage of `src/cdb_catalog.c` after this change is ≥ the #18 ratchet floor (no regression) and is measurably higher than the pre-change baseline; the coverage gate reports green.
AC21: No source file under `src/` has a behavior change; if a testability/UB seam was unavoidable, it is explicitly documented in the PR description and limited to a non-behavioral seam (listed in §8), with the diff reviewed as such.
AC22: Every added test asserts the returned `cdb_status` (or output) on each negative/NULL/abuse path — no negative-path test that merely calls without asserting the outcome.

## 6. Data classification
- **Source code & test code** — *public* (open-source engine repo); no secrets.
- **Synthetic catalog fixtures** (store/link/schema/field records, fault-injection bit patterns) — *public*, wholly synthetic, generated in-test.
- **No PII / PHI / cardholder / restricted data** touched or stored by these tests. No production data used (none exists for a storage-engine unit test).

## 7. Security, privacy & compliance requirements
- **Trust boundary surfaced for design/threat-model note:** `decode_store`, `get_link_type`, `read_record`, and `get_either` parse **untrusted, possibly-corrupt serialized records** from disk. The ratchet must include **negative/abuse-path** coverage proving these fail **closed** (`CDB_E_CORRUPT`/`CDB_E_NOT_FOUND`, no OOB read, no crash, no silent wrong result) on malformed/flipped input (AC17). This is the architect's threat-model locus; this spec only mandates the abuse-path tests.
- **Fail-closed assertion discipline:** NULL/negative/oversize inputs must return a defined error status, asserted explicitly (AC12/AC13/AC22) — guards-before-deref required in test code (AC3).
- **No secrets** in tests or fixtures; nothing logged that could leak data (N/A — synthetic).
- **Compliance regimes:** none applicable (no personal/regulated data). SSDLC testing mandate (abuse-path coverage of untrusted-input parsers) is the governing requirement.

## 8. Assumptions, risks & open questions
- **[Assumption]** `src/cdb_catalog.c` needs **zero** behavior change; all gaps are reachable from the public API + `cdb_faultdev` fault injection (existing patterns in `test_catalog.c` support this). If true, the behavioral-gate "site with diff" is the **new test file** (named first in each `sites:` line); the named src symbol is the coverage subject the test must drive, not an edited site.
- **[Risk]** A branch proves genuinely unreachable from the public surface without a testability/UB seam. **Mitigation / open question:** the engineer must *not* edit `src/` to reach it silently — surface it; the architect decides whether a minimal, documented non-behavioral seam is warranted (AC21) or the line is accepted as defensive/unreachable under the ratchet.
- **[Open question — needs decision before done]** Does the #18 ratchet gate assert a specific numeric line-coverage floor for `src/cdb_catalog.c`, or only "no regression + rise"? AC20 is written to the latter; confirm the exact oracle the gate uses.
- **[Open question]** For the behavioral-gate mapping on a **test-only** change, confirm the gate accepts the new test function (in the new file) as the `sites` diff-bearing symbol; if it instead requires the covered `src` symbol to show a diff, this test-only increment cannot satisfy it and the gate config (not the spec) must accommodate coverage-ratchet PRs.
- **[Risk]** Fault-injection offsets for the second-copy/corrupt branches (AC17) are layout-sensitive; tests must locate pages via `cdb_pager_lookup` (as existing redundancy tests do) rather than hard-coded offsets, to stay deterministic across page-format changes.