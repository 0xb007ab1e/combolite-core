# Requirements Spec — cdb_rowgroup.c Coverage Ratchet (refs #18)

## 1. Problem & business outcome
`src/cdb_rowgroup.c` (row-group build/read/parse for column-oriented tables, spec 9.12 / 14.10.2) carries error, edge, and branch paths — chiefly corruption/abuse rejections in the header and chunk decoders — that the current suite does not exercise. Untested rejection paths are unproven: a regression that turns a `CDB_E_CORRUPT`/`CDB_E_NOT_CANONICAL` guard into silent acceptance would ship undetected.

**Outcome (measurable):** raise gcov **C line coverage of `src/cdb_rowgroup.c` toward 100%**, clearing the #18 ratchet floor (new floor = post-change measured line %, never regressing), with every added path asserting the exact returned status. Success metric = ratchet gate PASS at the raised line-coverage threshold for this one file, no src behavior change.

## 2. Scope & non-goals
**In scope**
- One NEW hermetic Unity test file `tests/test_cdb_rowgroup_ratchet.c`, registered via a single added `cdb_add_test` line in `tests/CMakeLists.txt`.
- Targeted unit tests covering the remaining uncovered error/edge/branch paths of `cdb_rowgroup.c`, including explicit negative/abuse-path tests.

**Non-goals (out)**
- No change to `src/cdb_rowgroup.c` behavior — **except** a genuine testability/UB seam, which MUST be explicitly called out, justified, and minimal (see AC14). Default = zero src diff.
- No edits to `tests/CMakeLists.txt` other than the `cdb_add_test` registration line(s).
- No change to other test files, other src files, the ratchet tooling, or `#18` config.
- No coverage target for any file other than `cdb_rowgroup.c`.
- Not chasing genuinely unreachable lines (e.g. `clen > UINT32_MAX`); call those out rather than contorting src.

## 3. Stakeholders & users
- **Owner / sign-off:** repo maintainer (john.annis@fablabfortsmith.org).
- **Consumers:** combolite-core engineers; the #18 coverage-ratchet gate; CI.
- **Users of the code under test:** internal callers of the row-group API (table layer).

## 4. Functional requirements
Each exercises a specific uncovered path and asserts the returned `cdb_status` (or boolean out-param). All tests hermetic (in-memory fault env, fixed buffers, existing `test_rowgroup.c` style), every local initialized at declaration, every pointer guarded before deref, NULL/negative inputs passed then the returned status asserted.

- **FR1 `cdb_rg_init` argument & sizing guards** — reject `rows==0`, `rows>CDB_RG_ROWS_MAX`, `cap` below `rows*ID_ITEM_MAX`, `work==NULL` (→ `CDB_E_INVALID_ARG`); undersized `work_size` (→ `CDB_E_BUFFER_TOO_SMALL`); succeed on a valid misaligned `work` pointer (alignment-skip branch).
- **FR2 Header decode corruption paths (`hdr_get`/`ref_get`/`stat_ok`)** — reject short buffers, out-of-range `rows`/`first`/`last`/`ncols`, malformed id ref, bad per-column field_id ordering/tag/`nulls`/`stored`, min/max pairing violations, non-orderable-with-stats, non-canonical statistic bytes, and `min>max` (`compare` c>0). All → `CDB_E_CORRUPT` (or propagated status).
- **FR3 `cdb_rg_load` / `cdb_rg_find` paths** — not-found returns; index `CDB_E_BUFFER_TOO_SMALL` mapped to `CDB_E_CORRUPT`; `cdb_rg_find` `done` (empty) and `klen!=8` (→ `CDB_E_CORRUPT`) branches.
- **FR4 Chunk load guards (`load_chunk`)** — reject `stored>chunk_cap` / `stored<2+bm` (`CDB_E_CORRUPT`), nibblet/overflow mismatch (`CDB_E_NOT_CANONICAL`), unsupported encoding byte (`CDB_E_UNSUPPORTED`), wrong null count / stray padding bits (`CDB_E_CORRUPT`), unsupported codec byte, and the LZMA2 `plain>cap || plain==0` and non-keeping (`CDB_E_NOT_CANONICAL`) branches. Cover the `CDB_CODEC_NONE` happy branch and (if LZMA2 available) the decompress branch.
- **FR5 Column reader edges (`cdb_rg_column_open`/`cdb_rg_column_next`)** — `i>=ncols` → `CDB_E_INVALID_ARG`; ids column (`i<0`); null-bitmap skip branch; bool/false-tag emit branch; `dcap` too small → `CDB_E_BUFFER_TOO_SMALL`; `done` path.
- **FR6 `cdb_rg_load_entries` corruption paths** — not-present, unreadable value, negative id, non-increasing ids, and first/last-mismatch → `CDB_E_CORRUPT`; plus the valid full-read success path.
- **FR7 `cdb_rg_write` validation & rollback** — reject `src==NULL`, `n==0`, `n>g->rows`, `ncols>CDB_TABLE_MAX_COLUMNS`, `cols==NULL` with `ncols>0`, bad per-column field_id/ordering/tag (→ `CDB_E_INVALID_ARG`); overlapping group → `CDB_E_EXISTS`; a mid-build failure triggers `free_built` cleanup and propagates the status.
- **FR8 `cdb_rg_get_row` paths** — found-but-`first>entry`, binary-search miss (`entry` absent), all-null column skip, and the successful row-rebuild path.
- **FR9 `cdb_rg_drop`** — `CDB_E_NOT_FOUND` when absent; success frees id + column chunks and deletes the index entry.
- **FR10 `cdb_rg_nib_moved`** — `oklen!=16` → `CDB_E_CORRUPT`; not-loaded → `CDB_E_NOT_FOUND`; `field==0` ids branch; column-field match branch; `r==NULL` / `addr!=old_addr` → `CDB_E_NOT_FOUND`; success updates addr and re-stores.
- **FR11 Registration & hermeticity** — the file is built and run via the added `cdb_add_test` line; the suite passes with no network/filesystem/wall-clock/shared-mutable-state dependence, under the project's sanitizer build.

## 5. Acceptance criteria
Oracle for every behavioral AC = the named Unity test runs green under `ctest` (and the sanitizer/warnings build), asserting the stated status/out-param; coverage oracle is AC12/AC13. Test ids use the form `combolite-core:test_cdb_rowgroup_ratchet::<fn>`.

AC1: `cdb_rg_init` returns `CDB_E_INVALID_ARG` for each of {rows==0, rows>CDB_RG_ROWS_MAX, cap<rows*ID_ITEM_MAX, work==NULL} and `CDB_E_BUFFER_TOO_SMALL` for undersized `work_size`.
    sites: cdb_rg_init
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_rg_init_arg_and_size_guards

AC2: `cdb_rg_init` returns `CDB_OK` and lays out a usable `cdb_rg` when given a deliberately misaligned `work` pointer (exercises the alignment-skip branch).
    sites: cdb_rg_init
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_rg_init_misaligned_work_ok

AC3: Each malformed header fixture (short buffer; out-of-range rows/first/last/ncols; bad id ref; bad column field_id order/tag/nulls/stored; min/max pairing; non-orderable-with-stats; bad stat bytes; min>max) makes `hdr_get` (via `cdb_rg_load`/`cdb_rg_find`) return `CDB_E_CORRUPT` (or the propagated error), never `CDB_OK`.
    sites: hdr_get, ref_get, stat_ok, compare
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_hdr_get_corruption_matrix

AC4: `cdb_rg_load` returns `CDB_OK` with `found==0` when absent, and maps an index `CDB_E_BUFFER_TOO_SMALL` to `CDB_E_CORRUPT`; `cdb_rg_find` returns cleanly on the empty/`done` case and `CDB_E_CORRUPT` when `klen!=8`.
    sites: cdb_rg_load, cdb_rg_find
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_rg_load_find_paths

AC5: `load_chunk` returns the exact status for each guard: `CDB_E_CORRUPT` (stored out of range, wrong null count, stray padding bits), `CDB_E_NOT_CANONICAL` (nibblet/overflow mismatch, non-keeping LZMA2), `CDB_E_UNSUPPORTED` (bad encoding byte, bad/unavailable codec byte), and `CDB_E_CORRUPT` for LZMA2 `plain>cap||plain==0`.
    sites: load_chunk
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_load_chunk_guards

AC6: `cdb_rg_column_open` returns `CDB_E_INVALID_ARG` for `i>=ncols` and opens the ids column for `i<0`; `cdb_rg_column_next` exercises the null-skip branch, the false/bool emit branch, returns `CDB_E_BUFFER_TOO_SMALL` when `dcap` is too small, and signals `done` at end.
    sites: cdb_rg_column_open, cdb_rg_column_next
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_column_open_next_edges

AC7: `cdb_rg_load_entries` returns `CDB_E_CORRUPT` for each injected id-stream defect (not-present, unreadable, negative, non-increasing, first/last mismatch) and `CDB_OK` on a well-formed stream.
    sites: cdb_rg_load_entries
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_load_entries_paths

AC8: `cdb_rg_write` returns `CDB_E_INVALID_ARG` for each invalid-argument case in FR7, `CDB_E_EXISTS` for an overlapping group, and on a forced mid-build chunk failure propagates the status after `free_built` cleanup (verified by a subsequent clean rebuild succeeding).
    sites: cdb_rg_write, free_built
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_rg_write_validation_and_rollback

AC9: `cdb_rg_get_row` sets `found==0` for `first>entry` and for an absent in-range entry, skips all-null columns, and rebuilds a correct object for a present entry (`CDB_OK`, bytes match expected).
    sites: cdb_rg_get_row
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_get_row_paths

AC10: `cdb_rg_drop` returns `CDB_E_NOT_FOUND` when the group is absent and `CDB_OK` (freeing id+column chunks and deleting the entry) when present, confirmed by a following load returning `found==0`.
    sites: cdb_rg_drop
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_rg_drop_paths

AC11: `cdb_rg_nib_moved` returns `CDB_E_CORRUPT` for `oklen!=16`, `CDB_E_NOT_FOUND` for an unloaded group / non-matching field / `addr!=old_addr`, and `CDB_OK` updating the ref for the ids (`field==0`) and a matching column, re-persisting via `hdr_store`.
    sites: cdb_rg_nib_moved
    tests: combolite-core:test_cdb_rowgroup_ratchet::test_nib_moved_paths

AC12: Measured gcov line coverage of `src/cdb_rowgroup.c` after this change is **strictly greater** than the pre-change baseline and meets/exceeds the #18 ratchet floor for this file (coverage gate PASS).
    sites: tests/test_cdb_rowgroup_ratchet.c
    tests: combolite-core:test_cdb_rowgroup_ratchet

AC13: The whole suite (including the new test) passes under the project's sanitizer + strict-warnings build with zero new warnings/leaks; the new test is deterministic and hermetic (no network, filesystem outside the fault env, wall-clock, RNG, or shared mutable state).
    sites: tests/test_cdb_rowgroup_ratchet.c
    tests: combolite-core:test_cdb_rowgroup_ratchet

AC14: `src/cdb_rowgroup.c` has **zero diff** unless a testability/UB seam is genuinely required; if one is introduced, it is minimal, documented in the PR with justification, behavior-preserving, and separately reviewed. (Non-behavioral gate oracle: `git diff --stat src/cdb_rowgroup.c` is empty, or the PR carries the called-out seam rationale.)

AC15: `tests/CMakeLists.txt` changes are limited to added `cdb_add_test(test_cdb_rowgroup_ratchet …)` line(s) — no other edits. (Oracle: reviewer diff check.)

AC16: Genuinely unreachable lines (e.g. `clen > UINT32_MAX` in `put_chunk`) are documented in the PR as not-covered-with-reason rather than forced; coverage expectation excludes them explicitly. (Oracle: PR notes present for any residual uncovered line.)

## 6. Data classification
- **Code under test / test fixtures:** **public/internal** — open-source embedded DB engine source; synthetic, in-memory test vectors only.
- **Data the tests touch:** synthetic row/column byte buffers in a fault-injecting in-memory env. **No PII/PHI/cardholder/restricted data.** No production data (master §5: never real data in tests). No persistence outside the test's own buffers.
- Handling/retention: none forced — no personal or regulated data present.

## 7. Security, privacy & compliance requirements
- **Trust boundary surfaced for design/threat-model:** `cdb_rowgroup.c`'s decoders (`hdr_get`, `ref_get`, `stat_ok`, `load_chunk`, `cdb_rg_load_entries`, `cdb_rg_nib_moved`) parse **persisted/untrusted bytes** (on-disk header, chunk frames, overflow key). The negative/abuse-path tests (AC3–AC7, AC11) are the required **adversarial proof** that these parsers **fail closed** (return a typed `CDB_E_CORRUPT`/`NOT_CANONICAL`/`UNSUPPORTED` status, never accept malformed input or read OOB) — per `topic-testing` adversarial mandate and `std-owasp-proactive` #5 (validate untrusted input).
- **Abuse/misuse cases to include:** truncated/over-long length fields, out-of-range counts, inconsistent null bitmaps/padding, non-canonical statistic encodings, codec-byte confusion, and mismatched move keys — each must be rejected, not crash or silently pass.
- **Memory safety:** tests run under ASan/UBSan (AC13); no new `unsafe`/OOB behavior. Pointer guards before deref required (`std-cwe` CWE-476/125/787).
- **Authz/regulatory:** none in play (library-internal, no auth surface, no GDPR/HIPAA/PCI data). No secrets involved.
- **No behavior relaxation:** the coverage gate and sanitizer gate are merge-blocking (master §1); an errored/skipped gate counts as fail.

## 8. Assumptions, risks & open questions
- **Assumption:** the #18 ratchet measures per-file gcov **line** coverage with a non-regressing floor, and this run targets only `src/cdb_rowgroup.c`. — *Confirm the exact metric (line vs. branch) and floor source before design.* **[OPEN — needs decision]**
- **Assumption:** existing helpers in `test_rowgroup.c` (fault env setup, column-table build) are reusable patterns; the new file may replicate the harness rather than share a header (keeps it hermetic, no edits to shared files). **[assumption]**
- **Risk:** some branches (e.g. forcing a specific `load_chunk` codec/overflow path, or a mid-build `cdb_rg_write` failure) may be hard to trigger without a fault-injection seam; LZMA2-dependent branches only run where the codec is available — tests must guard on `cdb_codec_available` and not fail on platforms without it. **[risk — may limit reachable %]**
- **Risk:** reaching 100% may require a UB/testability seam in src; if so it escalates to AC14's called-out path and separate review — **do not** silently change behavior to chase a number. **[risk]**
- **Open question:** Is any residual uncovered line acceptable for the ratchet to PASS (ratchet = "≥ floor, non-regressing"), or is a hard 100% required for this file? **[OPEN — needs decision before "done"]**
- **Open question:** Preferred ctest/Unity test-id convention for the traceability record — confirm the `combolite-core:test_cdb_rowgroup_ratchet::<fn>` form maps to how the behavioral gate resolves tests. **[OPEN]**