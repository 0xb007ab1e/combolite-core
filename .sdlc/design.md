I have full grounding. Writing the design.

---

# Design — combolite-core: `cdb_nib.c` coverage ratchet (ref #18)

## 1. Nature of the change
Brownfield, **test-only** increment. One new hermetic Unity translation unit + one `cdb_add_test` line. **Zero production diff** to `src/cdb_nib.c` (ADR-1). Private helpers (`read_page`, `record_at`, `compact`, `place`, `unplace`, `rekey`, `open_index`, `move_page`, `moved`) are `static` — reached only through the public `cdb_nib_*` API and through **crafted on-disk page bytes**, never via new src exports.

## 2. Components

| Component | Responsibility |
|---|---|
| **Hermetic harness** (`setUp`/`tearDown`/`open_db`) | Mirror `test_nib.c`: fault-env arena + in-memory pager + `cdb_db_open`. No network/clock/fs/RNG/shared-mutable state (AC15). Re-init per test for order-independence. |
| **Nibblet fixture helpers** | `put_nib()` → insert a small record via the doc API (kind REVISION) and return its `(page, slot)` addr; `read_raw()`/`write_raw()` → `cdb_pager_read`/`cdb_pager_write` a page into a local buffer to fabricate adversarial bytes at `cdb_page_payload_offset`. |
| **13 behavioral test functions** | One per AC1–AC13, named exactly as the spec `sites:` lines (traceability). |
| **`main`** | `UNITY_BEGIN` → `RUN_TEST(...)` ×13 → `UNITY_END`. |

## 3. Data flows
- **Happy/edge:** test → `cdb_nib_*` → private helpers (`read_page`→`record_at`/`place`/`compact`/`unplace`/`rekey`/`open_index`). Direct-call entries: `cdb_nib_is/page/slot/addr_store/addr_load/fits` (pure); DB-backed entries: `put/rewrite/get/free/merge/sweep_page`.
- **Corrupt-input (security):** `put_nib()` → real nibblet page → `read_raw()` → mutate payload/slot-dir/record-header bytes → `write_raw()` (with a chosen page header type) → re-enter via `cdb_nib_get`/`rewrite`/`free` → assert typed `CDB_E_CORRUPT`/`CDB_E_UNSUPPORTED`, never UB.
- **Merge/sweep:** doc API inserts (nibblets) → delete most / drop store → `cdb_db_reconcile` (→`cdb_nib_merge`) or direct `cdb_nib_sweep_page`, giving real owner back-references for `moved()`.

## 4. Trust boundaries — STRIDE
Boundary surfaced by spec §7: `read_page` / `record_at` / `cdb_nib_addr_load` consume **untrusted persisted state** (CWE-20/125/476). These remain the **complete-mediation** parse points; this increment is the *proof* they fail closed.

- **T (Tampering):** fabricated corrupt pages (wrong page type, `payload_len≠cap`, `P_DIR+count·SLOT>low`, `low>cap`, `free>cap`, `rlen<REC_HDR`, `off<low`, `off+rlen>cap`, `REC_HDR+oklen>rlen`, 8/10-byte addr with page `>PAGE_MASK`) → each must return a typed status (AC1, AC12). **Verify-the-gate:** feed known-bad bytes, assert the parser **returns error** (not a silent pass).
- **I (Information disclosure) / E (Elevation):** `record_at` off/len bounds prevent OOB read past a record/page — the abuse suite asserts `CDB_E_CORRUPT` before any `memcpy` (AC8/AC12).
- **D (DoS):** no unbounded paths added; fixtures bounded to the arena (AC15).
- **S/R:** not applicable (no identity/audit surface in unit tests).
- NULL/negative mediation: every public entry admitting a NULL/invalid arg is called with one; status asserted, no unguarded deref (AC13, AC18).

## 5. Key ADR decisions
- **ADR-1 — Zero src diff; reach privates via public API + crafted pages.** Default is no `cdb_nib.c` change (AC17). FR11 seam applies only if a branch is provably unreachable — then minimal, justified, separately reviewable. *Decision: none anticipated; corrupt branches are reachable by `cdb_pager_write` read-modify-write of real nibblet pages.*
- **ADR-2 — Reuse the `test_nib.c` fault-env harness** (sanctioned hermetic setup) verbatim in shape; do not invent new wiring.
- **ADR-3 — Fabricate corruption by rewriting real nibblet pages through the pager**, not by exporting internals — keeps the attack surface honest and the src diff zero.
- **ADR-4 — One file + one `cdb_add_test` line** (AC16); no other test/build edits.
- **ADR-5 — Target is per-file C *line* coverage** (AC14): where enumerated branches share an `||` line, line coverage is satisfied by any operand, but the suite still exercises each branch for security value and to not regress branch coverage.
- **ADR-6 — Residue documented, never forced:** a genuinely unreachable line is recorded in the PR, not chased past the gate or gated-around.

## 6. AC → site → coverage-target map (traceability)
`test_addr_codec_edges`(addr_load/store) · `test_fits_branches`(fits) · `test_put_invalid_args`(cdb_nib_put) · `test_rewrite_null_fits` / `test_rewrite_softrejects` / `test_rewrite_corrupt_slot` / `test_rewrite_resize_matrix`(cdb_nib_rewrite+compact) · `test_get_paths`(get/record_at) · `test_free_paths`(free/unplace) · `test_merge_paths`(merge/move_page/moved) · `test_sweep_paths`(sweep_page) · `test_corrupt_page_failclosed`(read_page/record_at) · `test_abuse_null_args`(all public). Process: AC14 ratchet, AC15 hermetic, AC16/17 scope, AC18 lint.

## 7. Risks
- Merge internals (`move_page`/`moved`) need real owners → drive via doc-API inserts+deletes+`reconcile` (mirrors `test_nib`), not synthetic pages.
- `read_page` `doc_buffers==NULL→UNSUPPORTED` reached by temporarily nulling `db.cfg.doc_buffers` around a `cdb_nib_get` call (restored in-test; hermetic).
- `NOT_FOUND→CORRUPT` reached by `get`/`rewrite` on a freed/never-allocated page id.

## Module manifest

```json
{"modules": [
  {"name": "nib_ratchet_tests", "paths": ["tests/test_cdb_nib_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity test file tests/test_cdb_nib_ratchet.c raising src/cdb_nib.c C line coverage toward 100%: fault-env harness mirroring test_nib.c; put_nib/read_raw/write_raw fixture helpers; 13 behavioral tests named exactly per spec sites (test_addr_codec_edges, test_fits_branches, test_put_invalid_args, test_rewrite_null_fits, test_rewrite_softrejects, test_rewrite_corrupt_slot, test_rewrite_resize_matrix, test_get_paths, test_free_paths, test_merge_paths, test_sweep_paths, test_corrupt_page_failclosed, test_abuse_null_args) covering AC1-AC13 error/edge/branch/abuse paths of cdb_nib_* and private helpers reached via public API + crafted corrupt pages (fail-closed CDB_E_CORRUPT/CDB_E_UNSUPPORTED/CDB_E_INVALID_ARG); every local initialized at declaration, every pointer guarded before deref, NULL/negative paths pass NULL then ASSERT status; main runs all 13. Append exactly one cdb_add_test(test_cdb_nib_ratchet) line to tests/CMakeLists.txt, no other build edits. Zero src/cdb_nib.c diff.", "depends_on": []}
]}
```

**Single module by necessity** — AC16 mandates exactly one new test translation unit (a Unity single-file suite with `setUp`/`tearDown`/`main` cannot be split into independently-buildable slices) plus one registration line. Implementation = one engineer slice. No further delegation needed.

### Returned summary
- **Built (design):** test architecture for `tests/test_cdb_nib_ratchet.c` — harness reuse, fixture helpers, 13 AC-aligned test sites, corrupt-page fail-closed strategy.
- **Decisions/ADRs:** ADR-1 zero src diff (privates via public API + crafted pages); ADR-2 reuse fault-env harness; ADR-3 pager read-modify-write corruption; ADR-4 one file + one `cdb_add_test` line; ADR-5 line-coverage target; ADR-6 document residue.
- **Trust boundary:** confirmed `read_page`/`record_at`/`cdb_nib_addr_load` as the complete-mediation parse points; STRIDE-T/I/E covered by the corrupt + abuse suites.
- **Gate status:** design phase — no code written, no tests run. No gated actions reached (no commit/push/PR/deploy). Nothing awaiting human approval.
- **Further delegation:** none — single module.