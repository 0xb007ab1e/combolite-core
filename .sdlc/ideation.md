Enough context. Producing the spec.

---

# Requirements Spec — cdb_table.c coverage ratchet (combolite-core #18)

## 1. Problem & business outcome
`src/cdb_table.c` (~2798 LOC, the relational/column-table engine) is materially under-tested. Repo sits under a **time-boxed §4 waiver** (`.jev/coverage.toml`: `line_min=50`, real line ~54% / branch ~48%; master §4 mandates 90%; waiver → issue #18, expiry 2027-02-12). Untested error/edge/branch paths in code that parses persisted (untrusted-on-disk) catalog settings/schema are a latent-defect and fail-closed-regression risk.

**Outcome (measurable):** raise **C line coverage of `src/cdb_table.c`** from its current baseline toward 100%, with branch coverage rising too, via added hermetic Unity tests — no production behavior change. Moves the project toward lifting the #18 waiver. Success metric: measured line-coverage delta for `src/cdb_table.c` is **strictly positive** vs. the pre-change baseline (target: cover the remaining reachable error/edge/branch paths; stretch ≥90% line for this file), suite stays green.

## 2. Scope & non-goals
**In scope**
- One NEW test file `tests/test_cdb_table_ratchet.c` adding targeted unit tests for `src/cdb_table.c` error/edge/branch and negative/abuse paths.
- Exactly the `cdb_add_test(...)` line(s) added to `tests/CMakeLists.txt` to register it.
- Hermetic tests in existing style (Unity, in-memory fault-env arena, synthetic data).

**Non-goals (explicit)**
- **No `src/` behavior change** — unless a genuine testability/UB seam is unavoidable; then it is **called out** (AC9) as a separate, justified, reviewed change, minimal in size. Default: zero `src/` diff.
- No edits to `tests/CMakeLists.txt` beyond the `cdb_add_test` line(s).
- No changes to other test files, build flags, the coverage floor, or the #18 waiver.
- Not chasing 100% of unreachable/defensive-only lines; not rewriting existing tests.
- No new third-party deps, no network/filesystem/clock reliance.

## 3. Stakeholders & users
- **Owner/engineer:** test author (this drive).
- **Consumers:** combolite-core maintainers; the JEV cpp line-coverage gate (#401/#403); the #18 ratchet tracking issue.
- **Sign-off:** combolite-core code review (security-focused: touches data-parsing paths) + green coverage/CI gate.

## 4. Functional requirements
- **FR1** New file `tests/test_cdb_table_ratchet.c` adds unit tests exercising currently-uncovered reachable paths in `src/cdb_table.c` (decoding: `parse_settings`/`parse_schema`/`get_uint`/`get_bool`/`get_ids`/`cdb_table_keep_setting` corrupt/absent branches; `table_get` not-a-table / dropped / unsupported branches; row changes `insert`/`replace`/`update`/`delete` abuse/overflow/schema paths; keys `array_key`/`row_key`/`key_part` edge paths; reads/accessors `find`/`scan`/`is_column`/`chunk_cap`/`describe`; column-oriented `col_committed_row`/`col_apply`/`fold`/`col_next_live`; catalog changes `create`/`add`/`drop`/`rename`/`widen`/`drop_index` invalid-arg paths).
- **FR2** Tests registered via a single added `cdb_add_test(test_cdb_table_ratchet)` line in `tests/CMakeLists.txt` (default submodule `combolite-core`); no other CMake edits.
- **FR3** Explicit negative/abuse-path tests: for each NULL/negative/corrupt input path, pass the bad input and **ASSERT the returned `cdb_status`** (fail-closed: typed error, not crash/UB/garbage).
- **FR4** Tests are hermetic & deterministic — in-memory arena/fault-env only; no network, wall-clock, real filesystem, or shared mutable state; synthetic data only (master §5).
- **FR5** Gate-friction hygiene in the test source: every local initialized at declaration; every pointer guarded before deref; for NULL/negative paths pass NULL then ASSERT status (no deref of a would-be-null out-param).
- **FR6** Net production coverage of `src/cdb_table.c` increases (line; branch non-regressing).
- **FR7** No `src/` behavior change; any unavoidable testability/UB seam is explicitly called out with justification and kept minimal.

## 5. Acceptance criteria
AC1: `tests/test_cdb_table_ratchet.c` exists, compiles under project warnings, and its Unity suite runs and passes (exit 0) via ctest target `combolite-core:test_cdb_table_ratchet`.
    sites: tests/test_cdb_table_ratchet.c
    tests: combolite-core:test_cdb_table_ratchet

AC2: Measured **line coverage of `src/cdb_table.c` is strictly greater** than the pre-change baseline, and branch coverage does not regress (coverage report delta over the file).
    sites: tests/test_cdb_table_ratchet.c
    tests: combolite-core:test_cdb_table_ratchet

AC3: Decoding error/absent branches are covered: feeding corrupt/non-object/absent/wrong-type settings and schema returns `CDB_E_CORRUPT` (or the documented status), asserted — not a crash. Covers `cdb_table_keep_setting`, `parse_settings`, `parse_schema`, `get_uint`/`get_bool`/`get_ids`.
    sites: tests/test_cdb_table_ratchet.c
    tests: combolite-core:test_cdb_table_ratchet

AC4: `table_get` lookup branches covered: not-relational store → `CDB_E_INVALID_ARG`; dropped store → `CDB_E_NOT_FOUND`; missing buffers/catalog → `CDB_E_UNSUPPORTED`; each asserted.
    sites: tests/test_cdb_table_ratchet.c
    tests: combolite-core:test_cdb_table_ratchet

AC5: Row-change abuse/edge paths covered and asserted: NULL/invalid row → `CDB_E_INVALID_ARG`; non-tx or failed-db → `CDB_E_STATE`; type/not-null violation → `CDB_E_SCHEMA`; column-layout over `chunk_cap`/buffer → `CDB_E_OVERFLOW`; delete of absent/non-live → `CDB_E_NOT_FOUND`; unique-key clash → `CDB_E_EXISTS`.
    sites: tests/test_cdb_table_ratchet.c
    tests: combolite-core:test_cdb_table_ratchet

AC6: Read/find/scan/accessor edge paths covered: no-primary-key find → `CDB_E_STATE`; unknown scan index → `CDB_E_NOT_FOUND`; malformed array key → `CDB_E_INVALID_ARG`; `is_column`/`chunk_cap`/`describe`/`column_id` not-found/invalid paths — each asserted.
    sites: tests/test_cdb_table_ratchet.c
    tests: combolite-core:test_cdb_table_ratchet

AC7: Catalog-change (DDL) invalid-arg/edge paths covered: `create` rejects (duplicate column names, bad/duplicate PK index, >max columns, layout>column, bad column/default); `add_column` duplicate/not-null-without-default; `drop_column` not-found / still-indexed; `rename`/`widen`/`create_index`/`drop_index` invalid-arg & not-found — each asserted.
    sites: tests/test_cdb_table_ratchet.c
    tests: combolite-core:test_cdb_table_ratchet

AC8: Column-oriented paths exercised on a `CDB_TABLE_LAYOUT_COLUMN` table: `col_committed_row`/`cdb_table_get` live+absent, `cdb_table_col_apply` insert/replace/delete with secondary-index maintenance, `fold_pending`/`col_next_live`, and `col_apply` on a non-column/absent store returning the documented status — asserted.
    sites: tests/test_cdb_table_ratchet.c
    tests: combolite-core:test_cdb_table_ratchet

AC9 (constraint, non-behavioral): `git diff` under `src/` is empty; OR, if a testability/UB seam was required, the `src/` diff is minimal and the test file (or PR body) contains an explicit `SEAM:` justification naming the function and reason. Reviewer confirms no logic/behavior change.

AC10 (constraint, non-behavioral): `tests/CMakeLists.txt` diff is exactly the added `cdb_add_test` line(s) — nothing else changed.

AC11 (process): every local in the new file is initialized at declaration and every pointer is guarded before deref (reviewer + clean build under project warnings/sanitizers); suite is hermetic (no network/fs/clock/global-mutable state).

AC12: Suite passes under the project's sanitizer build (ASan/UBSan) — abuse-path inputs produce typed statuses with no memory-safety finding.
    sites: tests/test_cdb_table_ratchet.c
    tests: combolite-core:test_cdb_table_ratchet

## 6. Data classification
- **Source & test code** — `public`/`internal` (OSS library). No PII/PHI/cardholder/restricted data.
- **Test fixtures** — synthetic in-memory byte buffers (encoded `cdb_value` objects, fault-env arena) — `public`. Master §5 honored: no production data in tests; no secrets.
- **Corrupt/adversarial inputs** — synthetic malformed serialized bytes fed to parsers; `public`. No real data, no persistence beyond the in-memory arena.
- **Net:** no regulated data in play; no retention/handling obligations triggered.

## 7. Security, privacy & compliance requirements
- **Abuse/misuse cases (required tests):** NULL pointers, negative/out-of-range integers, corrupt/non-object/wrong-type serialized settings & schema, over-cap rows, duplicate keys. Expected: **fail closed** — a documented `cdb_status` error, never crash, UB, or silent wrong result. This is the adversarial-input proof for the parse/validate surface (`topic-testing` adversarial; `std-owasp-proactive` #5; `std-cwe` CWE-20/-119/-125/-190 — memory safety on untrusted bytes).
- **Trust boundary to threat-model (flag for architect, `workflow-threat-model`):** `src/cdb_table.c` decodes **persisted catalog settings/schema and stored rows** — on-disk bytes are an untrusted-input boundary (tampering/corruption → `CDB_E_CORRUPT`). These tests assert the boundary fails closed; the architect owns modeling the boundary. No new boundary is introduced by this change.
- **No authz/secrets surface:** library-local; no network, auth, or credentials. No secrets in code or test data (`workflow-secrets`).
- **Compliance:** none beyond master §4/§5 and the #18 coverage waiver this work advances. No GDPR/HIPAA/PCI in scope.
- **Sanitizers:** abuse-path tests must pass under ASan/UBSan (memory-safety verification of the parsers under hostile input).

## 8. Assumptions, risks & open questions
- **Assumption:** existing coverage tooling (JEV cpp line-coverage gate) measures `src/cdb_table.c` per-file and can report the baseline→after delta that gates AC2. *(verify before build)*
- **Assumption:** the Unity/fault-env harness used by `test_coltable.c` (in-memory arena, `cdb_faultenv`, `col_work`) is sufficient to reach the targeted branches without touching the real filesystem.
- **Assumption:** `combolite-core:test_cdb_table_ratchet` is the ctest name produced by `cdb_add_test` (default submodule `combolite-core`); it is both the AC "site" and "test" id for this C/Unity/ctest project (no pytest nodeids). Engineer refines to the exact RUN_TEST set.
- **Risk — zero-diff vs. gate "site":** behavioral ACs name the **new test file** as the implementing site (it carries the diff); `src/cdb_table.c` is intentionally zero-diff (AC9), so it must NOT be named as a behavioral site or the gate would BLOCK on zero diff. Architect/engineer keep sites pointed at the test file.
- **Risk — unreachable lines:** some defensive/`default:`/OOM branches may be unreachable without a fault-injection seam; AC2 requires only a strictly-positive delta, not 100%. Genuinely-unreachable lines are documented, not forced.
- **Risk — accidental `src/` change:** mitigated by AC9/AC10 diff constraints.
- **Open question (needs decision before design):** is any `src/` **UB/testability seam** pre-authorized, or must the work stay strictly zero-`src`-diff and simply skip paths only reachable via a seam? Default assumed: **zero `src` diff**; a seam requires explicit call-out + reviewer approval (gated).
- **Open question:** target for this file — strictly-positive delta (minimum bar) vs. an explicit ≥90% line goal for `src/cdb_table.c`? Spec sets positive-delta as the pass bar, ≥90% as stretch; confirm if the ratchet step demands a specific number.