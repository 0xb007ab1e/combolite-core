Analysis complete. I have the full picture: the SUT (`src/cdb_rowgroup.c`, 831 lines), the existing harness/style (`tests/test_rowgroup.c`), and the build registration (`tests/CMakeLists.txt`, including the malformed accel block I must avoid). This is a brownfield **test-only** increment — the "design" is a test architecture plus the trust-boundary/STRIDE framing that justifies the adversarial tests.

---

# Design — `cdb_rowgroup.c` Coverage Ratchet (refs #18)

## 1. Context & constraint envelope
- **Goal:** raise gcov **line** coverage of `src/cdb_rowgroup.c` toward 100%, clearing the #18 non-regressing floor, by exercising uncovered error/edge/branch paths — each asserting the exact typed `cdb_status`.
- **Hard constraints (from AC14/AC15, master §1 atomicity):**
  - `src/cdb_rowgroup.c` **zero diff** by default (UB/testability seam only if genuinely required → escalate as called-out gate request).
  - `tests/CMakeLists.txt` touched **only** by added `cdb_add_test(...)` line(s).
  - Exactly **one new file**: `tests/test_cdb_rowgroup_ratchet.c`. No other test/src/tooling edits.
  - Harness **replicated** in the new file (no shared header) → keeps shared files untouched and the suite hermetic.

## 2. Components & interfaces
This is a single test executable plus its registration. No production components.

| Component | Path | Responsibility | Interface consumed |
|---|---|---|---|
| Ratchet test suite | `tests/test_cdb_rowgroup_ratchet.c` | Harness replica + 11 AC test functions (`setUp`/`tearDown`/`main` + `RUN_TEST`) | Public `cdb_rg_*` API; `cdb_index_get/put`, `cdb_nib_get/put`, `cdb_overflow_*` as **persisted-byte mutation seams**; `cdb_faultenv` in-memory env |
| Build registration | `tests/CMakeLists.txt` (appended line) | Build + register the executable under `ctest` | `cdb_add_test(name)` → test id `combolite-core:test_cdb_rowgroup_ratchet` |

**Test-id contract (traceability):** `combolite-core:test_cdb_rowgroup_ratchet::<fn>`, `<fn>` verbatim from the ACs — these are the behavioral gate's named-test sites; do not rename.

## 3. Data flow (every test, uniform shape)
```
setUp: cdb_faultenv_init → in-memory arena (no fs/network/clock/RNG)
  ↓
open_db + make column-oriented table + cdb_rg_init  (valid baseline group)
  ↓
[for corruption ACs] read persisted bytes (index value / nib chunk / overflow)
     → mutate ONE field to an abuse vector → write back via same store API
  ↓
invoke cdb_rg_* (decode path)  ──►  ASSERT exact typed status
     (NULL/negative inputs: pass NULL then assert returned status — never deref)
  ↓
[restore] write original bytes back → assert clean path still CDB_OK  (proves no collateral)
tearDown: {}  (all state static/arena-scoped; order-independent)
```
Mutation seams are **read-modify-write on the persisted representation** (header bytes in the groups index; chunk frame bytes in the nibblet/overflow store) — the established `test_corrupt_header` pattern, extended to the chunk decoder. This reaches `hdr_get`/`ref_get`/`stat_ok`/`compare` (via header-value mutation) and `load_chunk`/`cdb_rg_column_next` guards (via ref-field mutation for `stored`/`nulls`/codec-byte, and nib/overflow content mutation for null-count / padding / encoding-byte). **No src change** required for the seam.

## 4. Trust boundaries & STRIDE
**Boundary:** persisted/on-disk bytes → `cdb_rowgroup.c` decoders. The decoders parse attacker-influenceable bytes (header, chunk frame, overflow move key). The negative tests are the required **adversarial fail-closed proof**.

| Decoder (site) | STRIDE | Threat | Control under test | Proof (AC/test) |
|---|---|---|---|---|
| `hdr_get`,`ref_get` | **T**amper | corrupt counts/lengths → OOB read / silent accept | bounds + range guards → `CDB_E_CORRUPT` | AC3 `test_hdr_get_corruption_matrix` |
| `stat_ok`,`compare` | **T**amper | non-canonical stat / `min>max` | canonical-value validate; `c>0` reject | AC3 (sites: `stat_ok`,`compare`) |
| `load_chunk` | **T/I/D** | bad `stored`/null-count/padding/codec byte → OOB (CWE-125), overflow (CWE-190), DoS | frame guards → `CORRUPT`/`NOT_CANONICAL`/`UNSUPPORTED` | AC5 `test_load_chunk_guards` |
| `cdb_rg_load_entries` | **T** | negative/non-increasing/mismatch ids | ordering + first/last invariants → `CDB_E_CORRUPT` | AC7 `test_load_entries_paths` |
| `cdb_rg_column_next` | **I** | undersized `dcap` | `CDB_E_BUFFER_TOO_SMALL`, no write | AC6 `test_column_open_next_edges` |
| `cdb_rg_nib_moved` | **S/T** | wrong-length / mismatched move key | `oklen!=16`, `addr!=old_addr` → typed reject | AC11 `test_nib_moved_paths` |
| `cdb_rg_write`/`free_built` | **E/D** | invalid args; mid-build failure leaking chunks | validation → `INVALID_ARG`/`EXISTS`; rollback frees + propagates | AC8 `test_rg_write_validation_and_rollback` |

**Memory safety (CWE-476/125/787):** all tests run under ASan/UBSan (AC13); every local initialized at declaration, every pointer guarded before deref, NULL/negative inputs passed then status asserted — no OOB, no UB introduced.

## 5. Key decisions (ADRs)
- **ADR-0001 — One replicated-harness test file, no shared header.** Satisfies parallel-edit atomicity (shared files untouched) and hermeticity; cost is harness duplication, accepted for isolation.
- **ADR-0002 — Reach decoders via persisted-byte mutation seams, not src hooks.** Adversarial coverage with **zero src diff** (AC14 default). Mutate index/nib/overflow bytes, invoke the public decoder, assert typed status, restore.
- **ADR-0003 — Guard LZMA2 paths on `cdb_codec_available`.** Codec-dependent `load_chunk`/`make_chunk` branches run only where available; absent-codec platforms **skip** (not fail) → portable (AC5, risk-#116). Residual codec-only lines excluded explicitly where unavailable.
- **ADR-0004 — Line-coverage target; residual genuinely-unreachable lines documented, not forced.** Ratchet = `≥ post-change floor, non-regressing`. Do **not** add a UB/testability seam to chase `clen>UINT32_MAX`-class unreachable lines — PR-note them (AC16). Resolves OQ (line metric; floor, not vacuous hard-100%).
- **ADR-0005 — Append registration at EOF of `tests/CMakeLists.txt`.** Avoids the malformed `test_accel_vulkan` block (lines 234–250); add a single `# refs #18` line only (AC15).

**Gate note:** AC14 permits a src seam only if a branch is otherwise unreachable without UB. If the builder hits that, it **stops and returns a gate request** (separate review per AC14) — it does not silently edit src.

## 6. Coverage map (test fn → sites → ACs)
`test_rg_init_arg_and_size_guards`→`cdb_rg_init`(AC1) · `test_rg_init_misaligned_work_ok`→`cdb_rg_init`(AC2) · `test_hdr_get_corruption_matrix`→`hdr_get,ref_get,stat_ok,compare`(AC3) · `test_rg_load_find_paths`→`cdb_rg_load,cdb_rg_find`(AC4) · `test_load_chunk_guards`→`load_chunk`(AC5) · `test_column_open_next_edges`→`cdb_rg_column_open,cdb_rg_column_next`(AC6) · `test_load_entries_paths`→`cdb_rg_load_entries`(AC7) · `test_rg_write_validation_and_rollback`→`cdb_rg_write,free_built`(AC8) · `test_get_row_paths`→`cdb_rg_get_row`(AC9) · `test_rg_drop_paths`→`cdb_rg_drop`(AC10) · `test_nib_moved_paths`→`cdb_rg_nib_moved`(AC11). Hermeticity/coverage oracle = AC12/AC13.

## 7. Module decomposition rationale
The new test file is **one atomic file** — its 11 functions + replicated harness cannot be split across engineers (same file = atomicity violation), so it is a single module. The build registration touches a **different** file (`tests/CMakeLists.txt`) and depends on the file existing → a second, tiny, disjoint module.

## MODULE MANIFEST

```json
{"modules": [
  {"name": "rowgroup_ratchet_tests", "paths": ["tests/test_cdb_rowgroup_ratchet.c"], "purpose": "New hermetic Unity suite: replicated fault-env/column-table harness + 11 AC test functions (test_rg_init_arg_and_size_guards, test_rg_init_misaligned_work_ok, test_hdr_get_corruption_matrix, test_rg_load_find_paths, test_load_chunk_guards, test_column_open_next_edges, test_load_entries_paths, test_rg_write_validation_and_rollback, test_get_row_paths, test_rg_drop_paths, test_nib_moved_paths) covering uncovered error/edge/branch + negative/abuse paths of src/cdb_rowgroup.c via persisted-byte mutation seams; zero src diff; every local initialized at declaration, every pointer guarded, NULL/negative passed then status asserted; LZMA2 branches guarded on cdb_codec_available", "depends_on": []},
  {"name": "rowgroup_ratchet_registration", "paths": ["tests/CMakeLists.txt"], "purpose": "Append a single `cdb_add_test(test_cdb_rowgroup_ratchet)` registration line at EOF under a `refs #18` comment (avoids the malformed test_accel_vulkan block); no other edits (AC15)", "depends_on": ["rowgroup_ratchet_tests"]}
]}
```

---

## Return summary
- **Built (design):** test-architecture + STRIDE trust-boundary framing for a brownfield coverage increment on `src/cdb_rowgroup.c`; 2-module manifest (disjoint paths, dependency-ordered).
- **Decisions/ADRs:** ADR-0001..0005 (replicated-harness single file; persisted-byte mutation seams; codec-availability guard; line-coverage ratchet with documented unreachables; EOF CMake registration).
- **Test status:** N/A at design phase — oracle is AC12 (coverage PASS) + AC13 (sanitizer/hermetic) at implement phase.
- **Gate requests awaiting human approval:** none now. **Conditional:** if implementation finds a branch unreachable without a src UB/testability seam, that escalates to the **AC14 gate** (minimal, justified, separately-reviewed src diff) — the builder must STOP and return a gate request rather than edit `src/cdb_rowgroup.c`. Commit/push/PR remain human-gated.
- **Further delegation:** the `rowgroup_ratchet_tests` module is a sizeable single slice (11 test fns + harness) but is file-atomic — **one engineer**, not splittable. `rowgroup_ratchet_registration` is a one-line slice gated behind it. No additional engineers requested.