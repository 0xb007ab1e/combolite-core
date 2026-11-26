# Requirements Spec — combolite-core: `cdb_schema.c` coverage ratchet (#18)

## 1. Problem & business outcome
`src/cdb_schema.c` is the schema parser/validator for an untrusted, encoded wire format (schemas + documents). Its error, edge, and branch paths are under-tested relative to the project's `#18` line-coverage ratchet. Untested parser paths on untrusted input are exactly where fail-closed behavior silently regresses.

**Outcome (measurable):** C **line coverage of `src/cdb_schema.c` rises toward 100%** and the `#18` ratchet floor for that file moves **up, never down**. Every remaining error/edge/branch path has an explicit negative/abuse test asserting the documented status. Brownfield: **no `src/` behavior change** (test-only), except a genuine testability/UB seam that must be explicitly called out and approved.

## 2. Scope & non-goals
**In scope**
- New test file `tests/test_cdb_schema_ratchet.c` (Unity, hermetic, existing `test_schema.c` style).
- One (or more) `cdb_add_test(...)` registration line(s) appended to `tests/CMakeLists.txt`.
- Negative/abuse + edge/branch tests for the currently-uncovered paths in `cdb_schema_check`, `cdb_schema_validate`, `parse_rule`, `parse_schema`, `check`, `validate_value`, `validate_object`.

**Non-goals**
- No change to `src/cdb_schema.c` behavior (public contract, return codes, control flow) — unless a testability/UB seam is unavoidable (§8 open question).
- No edits to `tests/CMakeLists.txt` beyond the `cdb_add_test` line(s).
- No edits to the existing `tests/test_schema.c`.
- No new schema features, no refactor, no perf work, no coverage work on other files.

## 3. Stakeholders & users
- **Owner / consumer:** combolite-core maintainers (the ratchet gate consumes the coverage delta).
- **Downstream:** callers of `cdb_schema_check` / `cdb_schema_validate` (cdb_doc), who rely on fail-closed parsing of untrusted bytes.
- **Sign-off:** combolite-core maintainer / the `#18` ratchet gate (automated) + reviewing architect.

## 4. Functional requirements
Each targets a specific uncovered path, asserting the status the source already documents.

- **FR1** — Cover `cdb_schema_check` rejection of bytes that fail `cdb_value_validate` / `cdb_value_read` (not just `NULL` and wrong-top-type, already covered).
- **FR2** — Cover `parse_rule` per-field type/range errors: `CDB_RULE_FIELD` wrong-type and negative; `CDB_RULE_REQUIRED` non-bool; `get_types` non-int/negative (via `CDB_RULE_TYPES` and `CDB_RULE_ELEM_TYPES`); `CDB_RULE_OBJECT`/`CDB_RULE_ELEM_OBJECT` non-object; a rules-array element that is not an object (`rv->type != CDB_TYPE_OBJECT`).
- **FR3** — Cover `check` recursion into a **bad `elem_object` sub-schema** (the `r.has_elem_object && check(...) != CDB_OK` branch; existing suite only covers bad `object`).
- **FR4** — Cover `parse_schema` rejecting a `fields` value that is not an array (`CDB_E_INVALID_ARG`).
- **FR5** — Cover `validate_value` max-length enforcement for **`CDB_TYPE_BINARY`** (existing suite covers string/array only).
- **FR6** — Cover `cdb_schema_validate` corrupt-input paths: unreadable schema bytes → `CDB_E_CORRUPT`; unreadable document bytes → `CDB_E_INVALID_ARG`.
- **FR7** — Cover `validate_object` defensive `CDB_E_CORRUPT` paths reachable by validating against a schema that never passed `cdb_schema_check`: a schema that reads but is not a schema object (`parse_schema != CDB_OK`), and a schema whose rules array holds a malformed rule (`parse_rule != CDB_OK`, each of its occurrences).
- **FR8** — The new test file is hermetic (in-memory buffers only, no fs/network/clock), registered via a single new `cdb_add_test` line, and gate-clean (every local initialized at declaration; pointers guarded before deref; NULL/negative paths pass NULL then ASSERT the returned status).
- **FR9** — The `src/cdb_schema.c` coverage ratchet floor is raised to the achieved line-coverage figure (toward 100%) and does not regress.

## 5. Acceptance criteria
AC1: new `tests/test_cdb_schema_ratchet.c` exists, builds, and passes under the project's standard (incl. sanitizer) test run.
    sites: tests/test_cdb_schema_ratchet.c
    tests: combolite-core:test_cdb_schema_ratchet
AC2: a test feeds `cdb_schema_check` bytes that fail `cdb_value_validate`/`cdb_value_read` (truncated/corrupt, non-NULL) and ASSERTs `CDB_E_INVALID_ARG`, exercising that branch.
    sites: test_check_corrupt_and_unread_bytes
    tests: tests/test_cdb_schema_ratchet.c::test_check_corrupt_and_unread_bytes
AC3: tests drive `parse_rule` with a `field` of wrong type, a negative `field`, a non-bool `required`, and a non-object `object`, each ASSERTing `CDB_E_INVALID_ARG` via `cdb_schema_check`.
    sites: test_parse_rule_field_type_errors
    tests: tests/test_cdb_schema_ratchet.c::test_parse_rule_field_type_errors
AC4: tests drive `get_types` failure via a non-int/negative `CDB_RULE_TYPES` and a non-int/negative `CDB_RULE_ELEM_TYPES`, and a non-object `CDB_RULE_ELEM_OBJECT`, each ASSERTing `CDB_E_INVALID_ARG`.
    sites: test_parse_rule_subschema_type_errors
    tests: tests/test_cdb_schema_ratchet.c::test_parse_rule_subschema_type_errors
AC5: a test places a non-object element in the rules array and ASSERTs `cdb_schema_check` returns `CDB_E_INVALID_ARG` (the `rv->type != CDB_TYPE_OBJECT` path in `parse_rule`).
    sites: test_parse_rule_non_object_element
    tests: tests/test_cdb_schema_ratchet.c::test_parse_rule_non_object_element
AC6: a test builds an array rule with a malformed `elem_object` sub-schema and ASSERTs `cdb_schema_check` returns a non-`CDB_OK` status, exercising the `elem_object` recursion branch in `check`.
    sites: test_check_bad_elem_object_subschema
    tests: tests/test_cdb_schema_ratchet.c::test_check_bad_elem_object_subschema
AC7: a test gives `CDB_SCHEMA_FIELDS` a non-array value and ASSERTs `cdb_schema_check` returns `CDB_E_INVALID_ARG` (`parse_schema` fields-type branch).
    sites: test_parse_schema_fields_not_array
    tests: tests/test_cdb_schema_ratchet.c::test_parse_schema_fields_not_array
AC8: a test validates a binary document field against a `max_len` rule, ASSERTing `CDB_E_SCHEMA` when over the limit and `CDB_OK` at the limit (binary branch of `validate_value`).
    sites: test_validate_binary_max_len
    tests: tests/test_cdb_schema_ratchet.c::test_validate_binary_max_len
AC9: a test passes `cdb_schema_validate` unreadable schema bytes and ASSERTs `CDB_E_CORRUPT`, and unreadable document bytes and ASSERTs `CDB_E_INVALID_ARG`.
    sites: test_validate_corrupt_schema_and_doc_bytes
    tests: tests/test_cdb_schema_ratchet.c::test_validate_corrupt_schema_and_doc_bytes
AC10: a test calls `cdb_schema_validate` with a readable-but-not-a-schema value (e.g. an int) so `parse_schema` fails inside `validate_object`, ASSERTing `CDB_E_CORRUPT`.
    sites: test_validate_schema_not_object_corrupt
    tests: tests/test_cdb_schema_ratchet.c::test_validate_schema_not_object_corrupt
AC11: a test calls `cdb_schema_validate` with a schema whose rules array holds a malformed rule (bypassing `cdb_schema_check`), ASSERTing `CDB_E_CORRUPT` from the `validate_object` defensive path(s).
    sites: test_validate_malformed_rule_corrupt
    tests: tests/test_cdb_schema_ratchet.c::test_validate_malformed_rule_corrupt
AC12: every NULL/negative/abuse path test passes the invalid argument explicitly (NULL or malformed bytes) and ASSERTs the returned `cdb_status` — no path merely constructs input without asserting an outcome.
    sites: tests/test_cdb_schema_ratchet.c
    tests: combolite-core:test_cdb_schema_ratchet
AC13: measured `src/cdb_schema.c` line coverage after this change is **≥** its pre-change figure and moves toward 100%; the `#18` ratchet floor for the file is updated to the new figure and the gate passes (no regression).
    sites: tests/test_cdb_schema_ratchet.c
    tests: combolite-core:test_cdb_schema_ratchet
AC14: `tests/CMakeLists.txt` diff is **only** the added `cdb_add_test(test_cdb_schema_ratchet ...)` line(s); no other lines changed.
AC15: `src/cdb_schema.c` has **zero diff** — OR, if a testability/UB seam was unavoidable, the diff is behavior-preserving and the seam is explicitly called out and approved in the PR (per §8).
AC16: the test suite is hermetic and deterministic — no filesystem, network, wall-clock, RNG, or shared mutable state beyond the existing static buffer/writer `setUp` pattern; runs clean under the project's sanitizer build.
    sites: tests/test_cdb_schema_ratchet.c
    tests: combolite-core:test_cdb_schema_ratchet

## 6. Data classification
- **Schema bytes, document bytes, type masks, field IDs (test fixtures):** **public / internal** — synthetic, in-memory, constructed per-test. No real data.
- **No PII / PHI / cardholder / restricted data** anywhere in scope. No production data in tests (satisfied by construction).
- No persisted data, no secrets, no logs produced.

## 7. Security, privacy & compliance requirements
- **Trust boundary (surfaced for design/threat-model, not modeled here):** `cdb_schema.c` parses **untrusted encoded bytes** (attacker-controlled schemas and documents) → parsed rules/values. This increment is the **adversarial / negative-path proof** for that boundary (master §4 adversarial testing; `std-owasp-proactive` #5 input validation; `std-cwe` CWE-20).
- **Fail-closed assertion is the point:** every abuse/edge test must assert the parser returns its **typed error** (`CDB_E_INVALID_ARG` / `CDB_E_SCHEMA` / `CDB_E_CORRUPT` / `CDB_E_UNSUPPORTED`) — never OK, never UB, never crash. Running under the sanitizer build is part of pass/fail (catches OOB/UAF on malformed input).
- **No new attack surface:** test-only change; no new exports, no `src` behavior change (AC15).
- **Privacy / compliance:** none applicable — C library component, no personal data, no regulated regime (GDPR/HIPAA/PCI all out of scope).
- **Abuse cases covered:** truncated/corrupt encodings, wrong-typed rule fields, out-of-range type masks, malformed rules reaching the validator without prior `check`, non-object rule elements (FR1–FR7).

## 8. Assumptions, risks & open questions
- **[Assumption]** `cdb_value_*` reader/writer helpers used by `test_schema.c` (e.g. `cdb_value_writer_init`, `cdb_value_begin_object`) are sufficient to hand-craft the malformed inputs FR6/FR7 need; where the writer cannot emit a deliberately-corrupt encoding, raw `uint8_t[]` literals (as in the existing `not_object` fixture) are used. *Validate before build.*
- **[Assumption]** Some branches (`cdb_value_object_iter`/`_next` failures on already-validated bytes) are **unreachable** on validated input and therefore legitimately excluded from the 100% target. **[Open question]** confirm whether the ratchet treats these as coverable; if required, they need a fault seam — see next.
- **[Open question / HOW-boundary for architect]** Does reaching the last residual branches require a **testability/UB seam** in `src/cdb_schema.c` (e.g. a fault-injection hook)? Per the brief, any such seam must be **explicitly called out and approved** before landing (AC15) — default is **no src change**, accept <100% if the residue is genuinely unreachable.
- **[Risk]** Coverage figure depends on compiler/`gcov` branch accounting; the achieved percentage (AC13) is "toward 100%," not a guaranteed exact 100%. Mitigation: ratchet records the *measured* floor and only forbids regression.
- **[Risk — low]** Writer buffer sizes (`sb`/`db_` = 1024) may be tight for deeply-nested fixtures; size new fixtures accordingly. 
- **[Dependency]** Exact `#18` ratchet mechanism (where the per-file floor is stored / how it's updated) must be confirmed with the maintainer so AC13 updates the right artifact.