Everything confirmed — all `_for_test` seams already exist, fixtures reusable from `test_blob_external.c`/`test_blob.c`. No src change needed. Here is the design.

---

# Design — `cdb_blob.c` Coverage Ratchet (#18), test-only increment

## 1. Summary / decision
Strictly **test-only** increment. One new Unity suite `tests/test_cdb_blob_ratchet.c` + one `cdb_add_test` line. All required testability seams (`cdb_blob_len_within_for_test`, `cdb_blob_external_path_for_test`) and fixtures (faultenv + `cdb_db`) already exist — **no `src/` edit, no new seam**. Ideation open question resolved: default assumption holds (strictly test-only); a seam would be a gated §8 escalation only if a residual line proves unreachable against gcov (shortfall accepted, ratchet still rises — not a silent edit).

## 2. Components & interfaces
Single component: the test suite. It is a **pure consumer** of the public `cdb_blob` API + two `_for_test` seams. No new interfaces, no new public API.

Fixture (lifted verbatim from `test_blob_external.c`, the closest match):
- `setUp()` → `init_env()` (faultenv arena/records), zero `cfg`, wire pager/record/catalog/doc buffers, `CDB_DURABILITY_FULL`.
- `open_db(name)` → `cdb_db_open(&db,&env,name,&cfg,&h)` with `settings()` (ADDR64, 512B page, little-endian).
- Writer/reader tests use `&db.pager`, plus static `scratch_buf[PAGE]` / `page_buf[PAGE]`.
- `tearDown()` closes db where a test left it open (each test closes its own db to stay order-independent, AC12).

Test functions = the ideation **named sites verbatim** (behavioral-gate traceability must line up):

| AC | Function (site == test name) | Target lines in `cdb_blob.c` | Fail-closed oracle |
|----|------------------------------|------------------------------|---------------------|
| AC3 | `test_blob_writer_guards` | write_begin NULL (42–43), `page_room==0` note*, write_chunk `!is_open`(71), `len==0`(73), `data==NULL`(75); write_end NULL/`out_ref==NULL`(128) | each returns documented `CDB_E_INVALID_ARG`/`CDB_E_STATE`/`CDB_OK` |
| AC4 | `test_blob_abort_guards` | write_abort NULL/`!is_open`(171), double-abort | each `CDB_OK` (idempotent) |
| AC5 | `test_blob_reader_guards` | read_begin NULL(226), `first_page==0 && total_len>0`→corrupt(263–264); read_chunk NULL/`out_len==NULL`(278), `cap>0 && dest==NULL`(280), truncated chain(298–299) | `CDB_E_INVALID_ARG` / `CDB_E_CORRUPT` |
| AC6 | `test_blob_read_verify_paths` | empty-blob verify-mismatch(250–257 →corrupt), `CDB_BLOB_NO_VERIFY` roundtrip(230 opt-out branch) | corrupt→`CDB_E_CORRUPT`; no-verify→`CDB_OK` + bytes |
| AC7 | `test_blob_len_within_guard` | `blob_len_within` both arms via `_for_test`(352–360): `<`, `==`(boundary), `>` | `CDB_OK` / `CDB_OK` / `CDB_E_OVERFLOW` |
| AC8 | `test_blob_external_guards` | `cdb_blob_external_path_for_test` NULL(505) + undersized `cap`(384–386); store/read_external NULL/invalid(410,457,461), not-external-flag(461–462), `CDB_E_UNSUPPORTED`(412,463), `CDB_E_BUFFER_TOO_SMALL`(470–471) | documented typed errors |
| AC9 | `test_blob_free_dedup_guards` | `cdb_blob_free` NULL(514)/trivial(516–517); `cdb_blob_free_db` NULL(654)/trivial(656–657); `cdb_blob_write_end_db` NULL(588); `blob_dedup_open` catalog-absent→`CDB_E_STATE`(553) | `CDB_E_INVALID_ARG`/`CDB_OK`/`CDB_E_STATE` |

\* `page_room==0`: likely unreachable with a valid pager — engineer dedups against gcov; if genuinely unreachable it is the §8 documented-shortfall line, not a forced seam.

`main()` runs the 7 `RUN_TEST` in order; returns `UNITY_END()`.

## 3. Data flows
`synthetic payload (deterministic) → public cdb_blob writer/reader/dedup/external API → faultenv in-memory files + in-memory pager → typed cdb_status`. No network, no wall-clock, no real FS outside the test binary dir (`CDB_TEST_TMPDIR`), no production data (AC12, master §5). Catalog-absent path for AC9 built by a **second `cfg` variant with `catalog_work.bytes == NULL`** (local to that test) to force `blob_dedup_open`'s `CDB_E_STATE`.

## 4. Trust boundaries (STRIDE)
Module under test is a trust boundary: **stored pages, external files, dedup entries = untrusted input**. The suite is test-only (adds no production boundary — threat-model note §7 confirmed). STRIDE framing drives the abuse cases:
- **Tampering / Information disclosure** → verify-mismatch, truncated chain, altered/oversized external file must return `CDB_E_CORRUPT`, never partial/silent-success. Asserted in AC5/AC6/AC8.
- **Denial of service (overflow)** → `blob_len_within` / inflated `total_len` must return `CDB_E_OVERFLOW`/`CDB_E_BUFFER_TOO_SMALL` before any size_t truncation or read. AC7/AC8.
- **Elevation / state abuse** → NULL/`!is_open`/double-abort/unopened-chunk must fail closed with the documented status, never deref. AC3/AC4/AC9 (gate-friction: every pointer guarded, every local init-at-decl, every NULL/negative path asserts the returned status — AC13).
No new Spoofing/Repudiation surface (no identity/audit change).

## 5. Key ADR decisions
- **ADR-1: Test-only, zero src diff.** Reuse existing `_for_test` seams; reject any convenience bypass seam (would expand attack surface, §7). A blocked 100% line → documented accepted-risk shortfall (master §7), gated, not a silent edit. → AC11.
- **ADR-2: One suite, 7 sites named to match the spec.** Keep ideation `sites:` strings verbatim so the behavioral named-site gate traces. → AC3–AC9.
- **ADR-3: Fixture lineage = `test_blob_external.c`.** Same faultenv+`cdb_db` harness, same style/asserts; dedup against `test_blob_external.c`/`test_blob_dedup.c` coverage so this suite targets only residual lines (§8 assumption). → AC10/AC12.
- **ADR-4: Minimal CMake surface.** Exactly one added `cdb_add_test(test_cdb_blob_ratchet)` line in the `#56` blob block; no other `CMakeLists.txt` diff (do not touch the pre-existing `test_accel_vulkan` merge artifact). → AC1/AC11.
- **ADR-5: Hermetic/deterministic.** Static synthetic payloads, per-test db open/close, order-independent, passes under sanitizer + repeat. → AC12.

## 6. Test / gate status
- Not yet implemented (design phase). Gates to pass at impl: clean `${CDB_WARNINGS}` build, `ctest -R test_cdb_blob_ratchet` exit 0, `src/` diff empty, `tests/CMakeLists.txt` diff = one line, gcov ratchet PASS (`src/cdb_blob.c` line cov ≥ pre-change & > #18 floor; target 100% / ≥90% branch).
- **No gate requests pending** (test-only, local, reversible — autonomous per `workflow-gated-actions`). A `src/` seam, if later forced, is the only escalation point.

## 7. Further delegation
None. Single small test file — one engineer slice.

---

## MODULE MANIFEST

```json
{"modules": [
  {"name": "test_cdb_blob_ratchet", "paths": ["tests/test_cdb_blob_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New Unity suite raising src/cdb_blob.c line coverage toward 100% via writer/reader/verify/len-guard/external/free-dedup guard + abuse-path tests (sites: test_blob_writer_guards, test_blob_abort_guards, test_blob_reader_guards, test_blob_read_verify_paths, test_blob_len_within_guard, test_blob_external_guards, test_blob_free_dedup_guards); faultenv+cdb_db fixture reused from test_blob_external.c; registered by exactly one added cdb_add_test(test_cdb_blob_ratchet) line; zero src/ edit", "depends_on": []}
]}
```

Note: single module — `tests/CMakeLists.txt` is edited only for the one `cdb_add_test` line (no other diff, AC11); no disjoint-path conflict since no peer module touches it.