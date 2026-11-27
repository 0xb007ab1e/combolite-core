I have enough grounding. Writing the spec.

---

# Requirements Spec — combolite-core: cdb_nib.c coverage ratchet (ref #18)

## 1. Problem & business outcome
`src/cdb_nib.c` (nibblet record store: shared-page packing, free-space index, compaction, merge, dropped-store sweep) is a persistence hot path whose on-disk-structure parsers (`read_page`, `record_at`, `cdb_nib_addr_load`) are a trust boundary against corrupt/hostile persisted state. Its C-line coverage sits below the #18 ratchet floor, leaving error/edge/branch paths — especially fail-closed `CDB_E_CORRUPT`/`CDB_E_INVALID_ARG` returns — unproven.

**Outcome (measurable):** raise `src/cdb_nib.c` C line coverage toward 100% and clear the #18 ratchet gate (coverage must not regress; delta ≥ the ratchet requires), with **zero production behavior change**, by adding targeted Unity unit tests. Success metric = ratchet gate PASS on the new coverage number for this file; every previously-uncovered error/abuse branch enumerated below exercised.

## 2. Scope & non-goals
**In scope**
- One NEW hermetic Unity test file `tests/test_cdb_nib_ratchet.c`, registered via a single (or minimal) `cdb_add_test(test_cdb_nib_ratchet)` line appended to `tests/CMakeLists.txt`.
- Targeted tests for the remaining error/edge/branch/abuse paths of the public `cdb_nib_*` API and the private helpers reachable through it (`read_page`, `record_at`, `compact`, `place`, `unplace`, `rekey`, `open_index`, `move_page`).

**Non-goals / explicitly out**
- NO change to `src/cdb_nib.c` or any production source **unless** a genuine testability/UB seam is unavoidable — if so it is called out as its own requirement (FR11) with justification, kept minimal, and separately reviewable; default is zero src diff.
- NO edits to `tests/CMakeLists.txt` beyond the added `cdb_add_test` line(s).
- NO new behavior, API, format, or perf work; NO refactor of cdb_nib.c; NO touching other test files or build wiring.
- NOT chasing 100% if a line is genuinely unreachable without a src seam — document the residue rather than force it.

## 3. Stakeholders & users
- **Owner / author:** john.annis@fablabfortsmith.org (test author).
- **Consumers:** combolite-core maintainers; the #18 coverage-ratchet gate; downstream SSDLC verification phase.
- **Sign-off:** ratchet/coverage gate verdict (deterministic) + security-focused reviewer for the parser/abuse-path tests.

## 4. Functional requirements
Each is independently testable; tests are added only in the new file.

- **FR1 — Address codec edges.** Cover `cdb_nib_addr_load` rejection of bad length and oversized page, and `cdb_nib_addr_store`/`cdb_nib_is`/`cdb_nib_page`/`cdb_nib_slot` for both 8- and 10-byte forms.
- **FR2 — `cdb_nib_fits` branches.** False when `doc_buffers == NULL`; false when `len > page_size/4`; true for an in-bounds len with buffers present.
- **FR3 — `cdb_nib_put` argument validation.** `CDB_E_INVALID_ARG` for oversized data (`!cdb_nib_fits`), `oklen > CDB_NIB_KEY_MAX`, and `need > cap - P_DIR`.
- **FR4 — `cdb_nib_rewrite` guard/edge matrix.** `fits==NULL` → `CDB_E_INVALID_ARG`; `db==NULL` / non-nibblet addr / oversized len / oversized oklen → `CDB_OK` with `*fits==0`; corrupt slot (`slot>=count`, `old_rlen==0`) → `CDB_E_CORRUPT`; grow-doesn't-fit → `CDB_OK, *fits==0`; same-size in-place; grow-fits (compaction path) and shrink both update free space + rekey.
- **FR5 — `cdb_nib_get` paths.** Non-nibblet addr → `CDB_E_INVALID_ARG`; successful copy; `*len > cap` → `CDB_E_BUFFER_TOO_SMALL` with `*len` set.
- **FR6 — `cdb_nib_free` paths.** Non-nibblet addr → `CDB_E_INVALID_ARG`; freeing the sole record frees the page (`cdb_pager_free` + index removal); freeing one of several rewrites page and rekeys.
- **FR7 — `cdb_nib_merge` paths.** No-op `CDB_OK` when `doc_buffers==NULL` and when no free-space index exists; `budget` clamp above `CDB_NIB_MERGE_BUDGET`; a real merge of ≥2 under-half-full pages that frees the emptied page and preserves owner back-references.
- **FR8 — `cdb_nib_sweep_page` paths.** `page_freed==NULL` tolerated; no-op when `db==NULL`, `doc_buffers==NULL`, or `!has_catalog`; a dropped-store record is unplaced, `*nibblets_freed` incremented, and an emptied page freed with `*page_freed==1`.
- **FR9 — Corrupt-input fail-closed parsers (security-relevant).** Through the public API, exercise `read_page` and `record_at` `CDB_E_CORRUPT` branches (wrong page type, bad `payload_len`, directory/low/free header invariants, `rlen<REC_HDR`, `off<low`, `off+rlen>cap`, `REC_HDR+oklen>rlen`) and the `NOT_FOUND→CORRUPT` and `doc_buffers==NULL→UNSUPPORTED` read paths — asserting a typed status, never UB/crash.
- **FR10 — Abuse/negative suite.** Explicit NULL-pointer and negative/boundary calls on every public entry that admits them: pass NULL/invalid then ASSERT the returned `cdb_status` (fail-closed), never deref unchecked.
- **FR11 — (Conditional) testability seam.** Only if a branch is unreachable without one: a minimal, justified src seam, called out explicitly and reviewed as a behavior-preserving change. Default: does not apply (no src diff).

## 5. Acceptance criteria
Behavioral ACs name the new Unity test function as the diff-bearing site and the CTest/Unity nodeid as its proof; the src function in parentheses is the coverage target. Process ACs carry no sub-lines.

AC1: `cdb_nib_addr_load` returns `CDB_E_CORRUPT` for `len∉{8,10}` and for a 10-byte form whose page `> PAGE_MASK`; round-trips both store/load forms (covers `cdb_nib_addr_load`/`cdb_nib_addr_store`).
    sites: test_addr_codec_edges
    tests: test_cdb_nib_ratchet::test_addr_codec_edges
AC2: `cdb_nib_fits` is false for NULL `doc_buffers` and for `len > page_size/4`, true otherwise.
    sites: test_fits_branches
    tests: test_cdb_nib_ratchet::test_fits_branches
AC3: `cdb_nib_put` returns `CDB_E_INVALID_ARG` on each of oversized data, `oklen>CDB_NIB_KEY_MAX`, and `need>cap-P_DIR`.
    sites: test_put_invalid_args
    tests: test_cdb_nib_ratchet::test_put_invalid_args
AC4: `cdb_nib_rewrite` with `fits==NULL` returns `CDB_E_INVALID_ARG` and performs no write.
    sites: test_rewrite_null_fits
    tests: test_cdb_nib_ratchet::test_rewrite_null_fits
AC5: `cdb_nib_rewrite` returns `CDB_OK` with `*fits==0` for a NULL db, a non-nibblet addr, an oversized len, and an oversized oklen (no mutation).
    sites: test_rewrite_softrejects
    tests: test_cdb_nib_ratchet::test_rewrite_softrejects
AC6: `cdb_nib_rewrite` returns `CDB_E_CORRUPT` for `slot>=count` and for a freed slot (`old_rlen==0`).
    sites: test_rewrite_corrupt_slot
    tests: test_cdb_nib_ratchet::test_rewrite_corrupt_slot
AC7: `cdb_nib_rewrite` covers same-size in-place, shrink, grow-fits (compaction), and grow-doesn't-fit (`*fits==0`) with free-space/index consistency after each.
    sites: test_rewrite_resize_matrix
    tests: test_cdb_nib_ratchet::test_rewrite_resize_matrix
AC8: `cdb_nib_get` returns `CDB_E_INVALID_ARG` for a non-nibblet addr and `CDB_E_BUFFER_TOO_SMALL` (with `*len` set) when `cap` is undersized; succeeds for an exact-fit buffer.
    sites: test_get_paths
    tests: test_cdb_nib_ratchet::test_get_paths
AC9: `cdb_nib_free` returns `CDB_E_INVALID_ARG` for a non-nibblet addr; frees the page when the last record is removed; rewrites+rekeys when records remain.
    sites: test_free_paths
    tests: test_cdb_nib_ratchet::test_free_paths
AC10: `cdb_nib_merge` is a `CDB_OK` no-op with NULL `doc_buffers` and with no index present, clamps `budget`, and merges ≥2 under-half-full pages — freeing the emptied page and keeping owner back-references valid.
    sites: test_merge_paths
    tests: test_cdb_nib_ratchet::test_merge_paths
AC11: `cdb_nib_sweep_page` tolerates `page_freed==NULL`, no-ops for NULL db / NULL `doc_buffers` / `!has_catalog`, and for a dropped-store record unplaces it, increments `*nibblets_freed`, and frees an emptied page with `*page_freed==1`.
    sites: test_sweep_paths
    tests: test_cdb_nib_ratchet::test_sweep_paths
AC12: Corrupt persisted state drives `read_page`/`record_at` to a typed `CDB_E_CORRUPT` (or `CDB_E_UNSUPPORTED` for NULL buffers) through the public API on every enumerated invariant — no crash, no UB, no silent wrong result (fail-closed).
    sites: test_corrupt_page_failclosed
    tests: test_cdb_nib_ratchet::test_corrupt_page_failclosed
AC13: Every public `cdb_nib_*` entry admitting a NULL/invalid argument is called with one and the returned `cdb_status` is asserted; no test dereferences an unguarded pointer.
    sites: test_abuse_null_args
    tests: test_cdb_nib_ratchet::test_abuse_null_args
AC14: `src/cdb_nib.c` C line coverage after these tests meets/exceeds the #18 ratchet floor and does not regress — ratchet gate returns PASS. (process)
AC15: Tests are hermetic — no network, wall-clock, filesystem, randomness, or shared mutable state; deterministic and order-independent; use the in-memory fault-env harness as the existing nibblet tests do. (process)
AC16: Only `tests/test_cdb_nib_ratchet.c` is added and `tests/CMakeLists.txt` changes are limited to the appended `cdb_add_test` line(s); no other file changes. (process)
AC17: `src/cdb_nib.c` has zero diff; if FR11 applies, the seam is the sole, explicitly-justified src change and is called out in the PR. (process)
AC18: Every local initialized at declaration; every pointer guarded before deref; NULL/negative paths pass NULL then ASSERT status — lint/analysis gate clean. (process)

## 6. Data classification
- **Test code & fixtures:** internal; synthetic in-memory data only. **No PII/PHI/cardholder/restricted data** touched — the suite constructs nibblet pages/records in a fault-env arena.
- **Subject of test (persisted page structures):** the production classification is unchanged; tests only fabricate adversarial byte patterns. No production data copied into tests (master §5).

## 7. Security, privacy & compliance requirements
- **Abuse/misuse cases are first-class** (FR9, FR10, FR12/AC12–AC13): corrupt-page and NULL/boundary inputs must yield typed, fail-closed statuses — this is the security value of the increment (CWE-20 improper input validation, CWE-125/476 on the parser surface). A crash/UB on any crafted input is a failing AC.
- **Trust boundary surfaced for threat-model (design phase, not owned here):** `read_page`/`record_at`/`cdb_nib_addr_load` consume untrusted persisted/on-disk state; the architect should confirm these remain the complete-mediation parse points. Flag only — no design prescribed here.
- **No secrets** in tests or fixtures; **no production data** in non-prod (master §5, `@rules/workflow-secrets.md`).
- **Compliance:** none triggered (no personal/regulated data). Traceability: this spec's ACs carry stable IDs → #18-linked issue → PR → the named Unity tests → ratchet verdict (`@rules/workflow-issue-tracking.md`).

## 8. Assumptions, risks & open questions
- **[Assumption]** The #18 ratchet measures per-file C line coverage for `src/cdb_nib.c` and fails closed on regression; "toward 100%" means ≥ the ratchet-required delta, not necessarily exactly 100%.
- **[Assumption]** The existing `test_nib.c` fault-env/`cdb_db_open` harness pattern is the sanctioned hermetic setup to reuse; private helpers are reached only through public API + crafted pages (no new src exports).
- **[Risk]** Some branches (e.g. certain `CDB_E_CORRUPT` header invariants) may be unreachable without a crafted-page write seam. *Mitigation:* fabricate corrupt pages via the pager/buffers in-test; escalate to FR11 only if truly blocked, with justification — do not force unreachable lines or relax the gate.
- **[Risk]** Merge/sweep paths depend on the free-space index and catalog being wired; harness must open a DB with catalog + doc buffers. *Mitigation:* mirror `test_nib.c` setup.
- **[Open question — needs decision before implementation]** Is any `src/cdb_nib.c` edit permitted at all for a UB/testability seam (FR11/AC17), or is the increment strictly zero-src-diff and any unreachable residue simply documented? Default assumed: **zero src diff; document residue** unless the maintainer approves a seam.
- **[Open question]** Confirm the exact ratchet floor/number to beat for `cdb_nib.c` so AC14 has a concrete pass threshold.