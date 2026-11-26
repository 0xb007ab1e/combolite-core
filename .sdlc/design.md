Everything confirmed — reachable without src change, writer API and constants all present. Here's the design.

---

# Design — `cdb_schema.c` coverage ratchet (#18)

## 1. Context & shape

Brownfield, **test-only** increment. Target: raise C line coverage of `src/cdb_schema.c` toward 100% by exercising uncovered error/edge/branch paths with hermetic Unity tests. One new test file + one `cdb_add_test` registration line. **Zero `src/` diff** (ADR-1). The whole deliverable is small and single-file; the only meaningful boundary is *test code* vs. *build registration* (different files → honors parallel-edit atomicity).

## 2. Components & interfaces

| Component | What | Interface consumed |
|---|---|---|
| `tests/test_cdb_schema_ratchet.c` | New Unity suite: builders + 10 named test functions + `main`/`UNITY_BEGIN…END` | `cdb_schema_check`, `cdb_schema_validate` (public, `src/cdb_schema.h`); `cdb_value_writer_*`, `cdb_value_write_{int,bool,null,string,binary}`, `cdb_value_begin/end_{object,array}`, `cdb_value_field`, `cdb_value_writer_len` (`include/combolite/cdb_value.h`); Unity `TEST_ASSERT_*` |
| `tests/CMakeLists.txt` (append) | Single `cdb_add_test(test_cdb_schema_ratchet)` line in the `#18` ratchet block | project `cdb_add_test` fn — links `combolite`, `combolite_testing`, `unity`, `CDB_WARNINGS`, sanitizer when `CDB_SANITIZE` |

**Reused fixture pattern (from `test_schema.c`, do not edit that file):** static `sb[1024]`/`db_[1024]` buffers + `sw`/`dw` writers re-init in `setUp()`; `schema_begin/end`, `rule_begin/end`, `rule`, `done_schema`, local `check`/`validate` helpers, `str`. New suite re-declares the builders it needs (hermetic, no cross-file sharing).

## 3. Data flow

```
per test:  build encoded bytes (cdb_value_writer  OR  raw uint8_t[] literal for deliberately-corrupt inputs)
             → cdb_schema_check(bytes,len,O,&trivial)          ─┐
             → cdb_schema_validate(schema,slen,doc,dlen,O)     ─┴→ cdb_status  → TEST_ASSERT_EQUAL_INT(expected, status)
```
In-memory only. No filesystem / network / clock / RNG / shared mutable state beyond the `setUp` static-buffer pattern (AC16). Runs under the project sanitizer build (part of pass/fail).

## 4. Trust boundary & STRIDE

**Boundary B1:** attacker-controlled encoded bytes (schemas + documents) → `cdb_schema.c` parser/validator. This increment *is* the adversarial negative-path proof for B1 (master §4; `std-owasp-proactive` #5; `std-cwe` CWE-20).

| STRIDE | At B1 | Covered by |
|---|---|---|
| **T**ampering | Truncated/corrupt encodings, wrong-typed rule fields, out-of-range type masks, malformed rules reaching validator without prior `check` | AC2, AC3, AC4, AC5, AC7, AC9, AC10, AC11 — each asserts typed error, never OK/UB/crash |
| **D**enial of service | Oversized/deep nesting bounded by the value-encoding nesting limit; max-len enforcement | AC8 (binary max_len); depth handled by encoder, not re-modeled |
| **I**nfo disclosure / **E**oP / **S**poofing / **R**epudiation | N/A — pure in-memory parser, no identities, secrets, persistence, or logs (§6 data classification: public/synthetic) | — |

**Fail-closed assertion is the point:** every abuse path asserts the parser returns its typed `cdb_status` (`CDB_E_INVALID_ARG` / `CDB_E_SCHEMA` / `CDB_E_CORRUPT`), validated under sanitizer (catches OOB/UAF).

## 5. ADRs

- **ADR-1 — No `src/` change; accept documented-unreachable residue.** All targeted branches (FR1–FR7) are reachable from the public API without a seam: the `validate_object` defensive `CDB_E_CORRUPT` paths are hit by calling `cdb_schema_validate` directly on hand-built schema bytes that bypass `cdb_schema_check` (AC10/AC11). Branches that can only fail on already-validated bytes (`cdb_value_*_iter`/`_next` mid-walk) are genuinely unreachable on valid input → excluded from the 100% target; **no fault-injection seam added** (AC15 → zero src diff). Default-deny posture: no UB hole opened for testability.
- **ADR-2 — Single test file, builder-local.** Re-declare builders inside the new suite rather than exporting shared helpers from `test_schema.c` (AC17 no-edit constraint; hermeticity; style parity).
- **ADR-3 — Raw-byte literals for corrupt inputs the writer can't emit.** Where `cdb_value_writer` cannot produce a deliberately-corrupt/unreadable encoding (AC9 unreadable bytes), use `const uint8_t[]` literals initialized at declaration (mirrors existing `not_object` fixture) — satisfies the gate's "init at declaration / guard before deref / assert the status" rule (AC12, FR8).
- **ADR-4 — Ratchet floor = measured figure, monotonic up.** AC13 records the *measured* post-change `src/cdb_schema.c` line coverage as the new #18 floor (toward 100%, not guaranteed exact — gcov branch accounting); gate forbids regression only. Exact floor-storage artifact confirmed with maintainer before landing (§8 dependency).

## 6. Gate-cleanliness contract (binds every test function)

Every local initialized at declaration; every pointer guarded before deref; NULL/negative/abuse paths pass the invalid argument explicitly (NULL or malformed bytes) **then ASSERT** the returned `cdb_status` — no input constructed without an asserted outcome (AC12). Function names are fixed to the ideation `sites:` names so the behavioral gate's named-site traceability lines up:

`test_check_corrupt_and_unread_bytes` (AC2), `test_parse_rule_field_type_errors` (AC3), `test_parse_rule_subschema_type_errors` (AC4), `test_parse_rule_non_object_element` (AC5), `test_check_bad_elem_object_subschema` (AC6), `test_parse_schema_fields_not_array` (AC7), `test_validate_binary_max_len` (AC8), `test_validate_corrupt_schema_and_doc_bytes` (AC9), `test_validate_schema_not_object_corrupt` (AC10), `test_validate_malformed_rule_corrupt` (AC11). All registered in `main` via `RUN_TEST`.

## 7. Module manifest

```json
{"modules": [
  {"name": "schema_ratchet_tests", "paths": ["tests/test_cdb_schema_ratchet.c"], "purpose": "New hermetic Unity suite covering uncovered error/edge/branch paths of src/cdb_schema.c (cdb_schema_check, cdb_schema_validate, parse_rule, parse_schema, check, validate_value, validate_object). Local builders mirroring test_schema.c style; 10 named negative/abuse-path test functions (sites test_check_corrupt_and_unread_bytes, test_parse_rule_field_type_errors, test_parse_rule_subschema_type_errors, test_parse_rule_non_object_element, test_check_bad_elem_object_subschema, test_parse_schema_fields_not_array, test_validate_binary_max_len, test_validate_corrupt_schema_and_doc_bytes, test_validate_schema_not_object_corrupt, test_validate_malformed_rule_corrupt) each asserting the typed cdb_status; setUp/tearDown + main with UNITY_BEGIN/RUN_TEST/UNITY_END. Gate-clean: every local initialized at declaration, pointers guarded before deref, invalid args passed explicitly then asserted. No src/ change, no edit to test_schema.c.", "depends_on": []},
  {"name": "schema_ratchet_registration", "paths": ["tests/CMakeLists.txt"], "purpose": "Append the single new cdb_add_test(test_cdb_schema_ratchet) line in the #18 coverage-ratchet block. ONLY that added line changes (AC14); no other line touched.", "depends_on": ["schema_ratchet_tests"]}
]}
```

## 8. Status, gates, delegation

- **Design status:** complete; no src seam required (ADR-1), so no approval gate on behavior change.
- **Test/gate status:** not yet built — design phase only. Build gates deferred to implementation (local sanitizer run + #18 ratchet).
- **Gate requests awaiting human approval:** none from architecture. One open dependency (not a blocker for build): **confirm with maintainer the exact #18 ratchet floor-storage artifact** (where the per-file figure lives / how AC13 updates it) before the coverage-floor bump lands.
- **Further-delegation needs:** none — 2 small modules, 1 engineer slice each; no parallel fan-out needed (single new file + one-line registration, disjoint paths).