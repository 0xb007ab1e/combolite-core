## Design — `cdb_table.c` coverage ratchet (combolite-core #18)

### 1. Context & shape
Brownfield, test-only increment. One new Unity suite reaches currently-uncovered reachable error/edge/branch paths in `src/cdb_table.c` (95 KB engine; static decoders + public table/DDL/row/read/column API). Mirrors the existing `test_table_cov{,2,3}.c` + `test_coltable.c` harness (in-memory `cdb_faultenv` arena, synthetic buffers, `cdb_db_config` with `col_work` for the column layout). **Zero `src/` diff is the default** (AC9); `tests/CMakeLists.txt` gets exactly one `cdb_add_test` line (AC10).

This is a **single cohesive `.c` file** deliverable. It cannot be split across engineers without violating parallel-edit atomicity (one file). → **one module.** The CMake registration line is coupled to the file and owned by the same slice.

### 2. Components & interfaces (what the suite drives)
Entry points are the public `cdb_table.h` surface + the `setUp/tearDown` harness; static decoders are reached transitively.

| Group (AC) | API / static reached | Target branches |
|---|---|---|
| Decode (AC3) | `cdb_table_keep_setting` (direct, crafted bytes) → `get_uint/get_bool/get_ids`; `parse_settings`/`parse_schema` via table open of a store with corrupt catalog settings/schema | non-object, absent id, wrong type, out-of-range → `CDB_E_CORRUPT` |
| Lookup (AC4) | `table_get` via any store op on non-relational / dropped / buffer-less store | `CDB_E_INVALID_ARG` / `CDB_E_NOT_FOUND` / `CDB_E_UNSUPPORTED` |
| Row change (AC5) | `cdb_table_insert/replace/update/delete` | NULL/non-object→`INVALID_ARG`; no-tx→`STATE`; type/not-null→`SCHEMA`; over `chunk_cap`→`OVERFLOW`; absent→`NOT_FOUND`; unique clash→`EXISTS` |
| Read/accessor (AC6) | `cdb_table_find/scan/is_column/chunk_cap/describe/column_id` + `array_key/row_key/key_part` | no-PK find→`STATE`; unknown index→`NOT_FOUND`; malformed array key→`INVALID_ARG`; not-found accessors |
| DDL (AC7) | `cdb_table_create/add_column/drop_column/rename_column/widen_column/create_index/drop_index` | dup names, bad/dup PK, >max cols, layout>col, bad default; dup add / not-null-no-default; drop not-found/still-indexed; widen/rename/index invalid-arg & not-found |
| Column layout (AC8) | `cdb_table_col_committed_row/get/col_apply/col_fold_pending` + `fold_pending/col_next_live` on `CDB_TABLE_LAYOUT_COLUMN` | live+absent; insert/replace/delete w/ secondary index; fold; `col_apply` on non-column/absent store |

All negative paths: **pass NULL/bad input → `TEST_ASSERT_EQUAL_INT` on returned `cdb_status`** (AC3/FR3/FR5); never deref a would-be-null out-param.

### 3. Data flow & trust boundary (STRIDE)
Single boundary in scope: **on-disk catalog settings/schema + stored row bytes → `cdb_table.c` decoders** (untrusted-on-disk). No new boundary introduced.

- **Tampering** (corrupt/truncated/wrong-type serialized settings/schema/rows): mitigation = decoders fail closed to `CDB_E_CORRUPT`/`CDB_E_SCHEMA`. **These tests are the proof** — synthetic malformed bytes, assert typed status, no crash/UB (CWE-20/-119/-125/-190).
- **Information disclosure / DoS** (over-cap row, oversized key): bounded → `CDB_E_OVERFLOW`, asserted; ASan/UBSan clean (AC12).
- **Spoofing/Repudiation/Elevation**: out of scope — library-local, no authz/secrets/network (FR4).

Test fixtures are synthetic `public` data; hermetic (no fs/clock/net/global-mutable) (FR4, master §5).

### 4. Key decisions (ADRs)
- **ADR-1 — Zero `src/` diff, default.** Cover only paths reachable from the public API + harness. Genuinely-unreachable defensive/OOM/`default:` lines are documented, not forced (AC2 = strictly-positive delta, not 100%). A seam is gated: requires explicit `SEAM:` call-out + reviewer approval (AC9). *Rationale:* non-behavioral increment; UB/testability seam is the only sanctioned `src` edit.
- **ADR-2 — Reuse the `test_coltable.c` harness verbatim** (fault-env arena, `col_work`, `cdb_db_config`). *Rationale:* the column-layout ACs (AC8) need `col_work`, which `test_table_cov.c` deliberately omits; the coltable harness already provisions it → reaches both layouts from one file.
- **ADR-3 — Drive static decoders through the public `cdb_table_keep_setting` hook with crafted bytes** for the directly-reachable `get_uint/get_bool/get_ids`/keep branches, and through **table-open of a store with injected-corrupt catalog records** for `parse_settings`/`parse_schema`. *Rationale:* no `src` seam needed to reach the parse surface.
- **ADR-4 — Sites point at the test file only.** Behavioral AC `sites:` = `tests/test_cdb_table_ratchet.c`; `tests:` = `combolite-core:test_cdb_table_ratchet`. `src/cdb_table.c` is **never** a named site (it is zero-diff; naming it would BLOCK the gate on empty diff). *Rationale:* the test file carries the implementing diff.
- **ADR-5 — Gate-friction hygiene as a coding standard in the file** (AC11): every local initialized at declaration; every pointer guarded before deref; one `RUN_TEST` per asserted path.

### 5. Verification
`combolite-core:test_cdb_table_ratchet` compiles under `${CDB_WARNINGS}`, runs green (AC1), passes under ASan/UBSan (AC12); coverage report shows strictly-positive line delta on `src/cdb_table.c`, branch non-regressing (AC2). `git diff src/` empty (AC9); `tests/CMakeLists.txt` diff = one line (AC10).

### Module manifest

```json
{"modules": [
  {"name": "test_cdb_table_ratchet", "paths": ["tests/test_cdb_table_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity suite raising C line/branch coverage of src/cdb_table.c via currently-uncovered error/edge/branch + negative/abuse paths: decode CDB_E_CORRUPT (cdb_table_keep_setting/get_uint/get_bool/get_ids/parse_settings/parse_schema), table_get INVALID_ARG/NOT_FOUND/UNSUPPORTED, row insert/replace/update/delete STATE/SCHEMA/OVERFLOW/NOT_FOUND/EXISTS, find/scan/is_column/chunk_cap/describe/column_id + array_key/row_key/key_part edges, DDL create/add/drop/rename/widen/create_index/drop_index invalid-arg & not-found, and CDB_TABLE_LAYOUT_COLUMN col_committed_row/col_apply/fold_pending/col_next_live — each asserting the returned cdb_status (fail-closed, no crash/UB). Reuses the test_coltable.c fault-env+col_work harness. Zero src/ behavior change (AC9); tests/CMakeLists.txt gets ONLY the single cdb_add_test(test_cdb_table_ratchet) registration line (AC10). All locals initialized at declaration; pointers guarded before deref; NULL/negative paths pass NULL then assert status (AC11). Implements AC1-AC12 of .sdlc/ideation.md; site=tests/test_cdb_table_ratchet.c, test=combolite-core:test_cdb_table_ratchet. References #18.", "depends_on": []}
]}
```

### Returned summary
- **Built (design):** one module — `tests/test_cdb_table_ratchet.c` + one-line registration in `tests/CMakeLists.txt`. Single cohesive file → single engineer slice (can't split a `.c` without breaking edit-atomicity).
- **Decisions/ADRs:** ADR-1 zero-`src`-diff default (seam gated); ADR-2 reuse coltable harness (gets `col_work` for AC8); ADR-3 drive static decoders via public `cdb_table_keep_setting` + corrupt-catalog table-open; ADR-4 sites=test file only (never name zero-diff `src`); ADR-5 gate-friction hygiene in-file.
- **Trust boundary:** on-disk settings/schema/row bytes → decoders; tests are the fail-closed proof (`CDB_E_CORRUPT`/`SCHEMA`/`OVERFLOW`), ASan/UBSan-clean. No new boundary.
- **Test + gate status:** design-time; not yet implemented/run. AC2 needs the live coverage baseline (open assumption in ideation §8 — engineer verifies per-file delta tooling before claiming pass).
- **Gate requests awaiting human approval:** none now. **Conditional:** if any path proves reachable only via a `src/` UB/testability seam, that `src` edit is a gated action (ADR-1/AC9) — engineer must STOP and return a `SEAM:` request; do not self-approve.
- **Further delegation:** none — single module, no sub-engineers needed.
- **Site-name consistency:** AC `sites:`/`tests:` (`tests/test_cdb_table_ratchet.c` / `combolite-core:test_cdb_table_ratchet`) match the module name and the `cdb_add_test` default `combolite-core:` prefix; no fix-ups required.