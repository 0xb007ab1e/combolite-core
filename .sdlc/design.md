Have enough. Full picture confirmed:
- `struct ws_item{store,entry,key_tag}` + `ws_from_record()` already map 1:1 to `cdb_wsring_key` (DATA→kind=DATA; WRITE_KEY→kind=KEYHASH). A2 **confirmed** — both record kinds are visible in `apply_range`'s existing read loop; no second pass.
- Region rooted by `cdb_header_region_find/set(feature=1)` → anchor (pinned page locator); ring bytes live in archive pages, CRC-protected.
- Both call sites live in **one file** `src/cdb_db.c` → must be **one** engineer slice (parallel-edit atomicity). PART 0 primitive in `src/cdb_pager.c` is a disjoint slice.

---

# Design — #60 B1: wire reconciled-write-set ring into the live commit path

## 1. Context & invariant
`coordinate_commit` blanket-rejects (`CDB_E_COLLISION`) whenever archive `committed_seq` moved past the tx base, regardless of overlap → disjoint writers straddling a peer reconcile false-collide (3–6%). Ring module/format/unit tests landed (PR#70). This run wires the **one missing primitive + two call sites + e2e test**, flips ADR/CHANGELOG. **SAFETY first**: never admit except on a proven covered-and-disjoint decision; every ambiguity → reject (no-worse-than-current).

## 2. Components & interfaces

### PART 0 — snapshot region read (new primitive, `src/cdb_pager.c`/`.h`)
```c
/* Reads the writeset-ring region bytes from the archive consistent with snapshot hs.
 * Locates the anchor via cdb_header_region_find(&hs->record, CDB_REGION_FEATURE_WRITESET_RING),
 * reads the region page bytes into caller scratch buf[0,cap), returns *len.
 * FAIL-CLOSED: absent anchor / unresolvable locator / short read / CRC-invalid / half-published
 * => CDB_E_NOT_FOUND (or CDB_E_CORRUPT) and *len=0 => caller takes the conservative reject.
 * No heap (ADR-0002): buf is caller-owned, sized to the ring region cap. */
cdb_status cdb_pager_read_wsring_region(cdb_pager *p, const cdb_storage *archive_st,
                                        const cdb_header_state *hs,
                                        uint8_t *buf, size_t cap, size_t *len);
```
Validation layered: locate anchor → resolve locator against `hs->record.anchor_root` → read page bytes → the ring's own per-header/per-entry CRC-32C (via `cdb_wsring_covers`/`_straddle_disjoint` decode) is the integrity oracle. A torn/half-published region fails CRC → cannot-read → reject. Region bytes treated as **untrusted input** (trust boundary 2).

### PART 1 — POPULATE (`merge_journals`, inside existing `cdb_pager_commit` at ~line 1272, `src/cdb_db.c`)
- During the apply loop, for each folded tx, collect its write-set keys by running `ws_from_record()` over the records in the applied range (reuse `apply_range`'s existing record walk — DATA + WRITE_KEY records both visible; map `ws_item`→`cdb_wsring_key`).
- Tag with the **to-be-committed seq** (the seq this `cdb_pager_commit` will publish = `db->pager.hs.record.committed_seq + 1`; confirm against pager, else STOP). `cdb_wsring_append(region, seq, keys…)` into the header-anchored region; format + `cdb_header_region_set` on first extend (marks-root pattern, `db->pager.dirty=1`).
- **Publish-after-sync**: append writes into pager pages flushed+synced by the *same* `cdb_pager_commit` that raises `committed_seq` → ring durable before the seq it tags is visible (FR4). Single-writer (baton holder). Do NOT touch the #33 `slot_in_use && !usable` guard.

### PART 2 — CONSULT (`coordinate_commit`, replacing lines 2851–2852, `src/cdb_db.c`)
```c
/* was: if (hs.record.committed_seq != db->pager.hs.record.committed_seq) return CDB_E_COLLISION; */
uint64_t base = db->pager.hs.record.committed_seq, cur = hs.record.committed_seq;
if (cur != base) {                       /* seq advanced: consult the ring */
    uint8_t region[CDB_WSRING_REGION_SCRATCH]; size_t rlen = 0;
    cdb_wsring_key own[WS_CACHE_CAP]; size_t nown = 0; int allow = 0;
    /* gather this tx's own keys (reuse ws_from_record over db->journal [tx_start,end));
       own-count > cap => leave allow=0 (fail-closed). */
    if (cdb_pager_read_wsring_region(&db->pager,&db->archive_st,&hs,region,sizeof region,&rlen)==CDB_OK
        && gather_ok)
        (void)cdb_wsring_straddle_disjoint(region, rlen, db->pager.order, own, nown, base, cur, &allow);
    if (!allow) return CDB_E_COLLISION;  /* ambiguity/overlap/incomplete-coverage => reject */
    /* allow==1: disjoint, proven-covered => fall through (ALLOW) */
}
```
Decision carried solely in `allow` (ring contract: non-OK status still leaves `allow=0`). Don't touch #42 bounded wait (`check_slot_collisions`) or the subsequent prepare/settle/scan.

## 3. Data flow
```
reconcile (baton holder)                     committer (peer)
  apply_range records --ws_from_record-->       coordinate_commit: cur!=base
    cdb_wsring_key[]                                cdb_pager_read_wsring_region(hs)  [PART0]
    cdb_wsring_append(seq=new_committed_seq)          -> region bytes (CRC-checked)
  cdb_pager_commit  --publish-after-sync-->        cdb_wsring_straddle_disjoint(base,cur,own)
    ring durable BEFORE committed_seq visible        allow? fall through : CDB_E_COLLISION
```

## 4. Trust boundaries (STRIDE)
| Boundary | S | T | R | I | D | E |
|---|---|---|---|---|---|---|
| **B1 baton-writer ↔ committer-reader** (mmap archive + fsync ordering; publish-after-sync) | single-writer baton | **T**: half-published region → ring CRC fail → reject (FR2) | marks/seq provenance unchanged | no record values in ring (Internal only) | **D**: bounded ring (`MAX_ENTRIES` 4096) + bounded scan; flood evicts→floor→conservative reject | reader can only *reject* or *fall through*; cannot admit on ambiguity |
| **B2 on-disk region bytes ↔ in-memory decode** (untrusted input) | — | **T**: per-header/entry CRC-32C validates before use | — | — | bounded decode | **E**: no code/exec from bytes; pure decode |
| **B3 snapshot `hs` consistency** (read reflects committed snapshot, not torn/later) | — | resolve locator vs `hs.anchor_root`; CRC + coverage predicate (`floor≤base ∧ top≥cur`) gate | — | — | — | inconsistent read → coverage/CRC fail → reject |

All three fail-closed → **provably no-worse-than-current** (any ring failure = today's blanket reject).

## 5. Key ADR decisions
- **AD-A (Q1/R2 resolved): PART 0 host = `src/cdb_pager.c`**, named `cdb_pager_read_wsring_region` (matches AC4 site). Rationale: pager owns page↔storage mapping + snapshot reads; `cdb_header.c` only decodes slots. SoC/SRP.
- **AD-B: region = header-anchored pinned page region**, addressed via `cdb_region_anchor.anchor` (pinned page locator, compaction-skipped); read path validated solely by ring CRC + coverage predicate. Region buffer is **caller-owned scratch** (ADR-0002 no-heap), sized to the ring cap (`CDB_WSRING_REGION_SCRATCH` = `HDR + MAX_ENTRIES*ENTRY`). *If the landed region-anchor convention differs (e.g. anchor is a raw physical offset), use that form; if it needs more than ADR-0004 describes, STOP and report.*
- **AD-C: write-set capture reuses `ws_from_record`** over `apply_range`'s existing record walk (A2 confirmed — no new pass); append tagged with the to-be-committed seq inside the existing `cdb_pager_commit` (publish-after-sync by construction).
- **AD-D: consult reuses the own-key gather** (same `ws_from_record` scan as `check_collisions`); `base=db->pager.hs.record.committed_seq`, `current=hs.record.committed_seq`; own-count > `WS_CACHE_CAP` → fail-closed reject.
- **AD-E: fail-closed is the only admit discipline** — decision in `*allow`; PART 0 cannot-read, incomplete coverage, overflow, torn/old-format → `CDB_E_COLLISION`.

## 6. Test strategy (behavioral gate)
`tests/test_coord_writeset_ring_e2e_f60.c` — deterministic multi-coordinator faultenv (modeled on `test_coord_bounded_wait_f42.c`):
- `test_disjoint_straddle_now_succeeds` (AC1/AC6) — **mandatory red→green**: `CDB_E_COLLISION` pre-wiring, success post-wiring.
- `test_overlap_straddle_still_rejected` (AC2) — same `(store,entry)` → `CDB_E_COLLISION` both.
- `test_reconciled_overlap_still_rejected` (AC3) — reconciled-away write set → `CDB_E_COLLISION`; ring forced not-to-cover → fail-closed reject.
- `test_unreadable_region_forces_reject` (AC4) — absent/torn/CRC-fail region → conservative reject.
- `test_populate_publishes_before_visible` (AC5) — ring durable before tagged seq visible.
- Regression untouched: `test_multiwriter_open` (#33), `test_coord_bounded_wait_f42` (#42), `test_coord_writeset_ring_f60`/`_cov_f60` stay green. Full `ctest` under `core-cpu-debug` (ASan+UBSan).

## 7. File integrity & scope
Every edited file written **whole** (full TU): `src/cdb_db.c` (~5439 LOC), `src/cdb_pager.c`+`.h`. No diff-as-source, no fragments, no stray files. **Scope guard:** do NOT modify ring module/format/unit tests, #33/#42 logic, or unrelated models; if a call site needs more than ADR-0004 describes → STOP and report.

## 8. Open items to confirm at implementation (default = reject)
- A3: `cdb_pager_commit` raises `committed_seq` by exactly one and the append lands in the same commit (confirm; else STOP).
- Region-anchor locator form (pinned lid vs physical offset) per the landed PR#70 convention (AD-B).

---

```json
{"modules": [
  {"name": "wsring_region_read", "paths": ["src/cdb_pager.c", "src/cdb_pager.h"], "purpose": "PART 0 primitive cdb_pager_read_wsring_region: snapshot-consistent, CRC-validated, fail-closed read of the writeset-ring region bytes from the archive located via cdb_header_region_find on hs (AC4); caller-owned scratch, no heap", "depends_on": []},
  {"name": "engine_wiring", "paths": ["src/cdb_db.c"], "purpose": "PART 1 POPULATE in merge_journals (collect each folded tx's write-set keys via ws_from_record, cdb_wsring_append tagged with to-be-committed seq inside the existing cdb_pager_commit, publish-after-sync, root anchor on first extend — AC5) + PART 2 CONSULT in coordinate_commit (replace blanket seq-moved reject at ~2851 with cdb_pager_read_wsring_region + cdb_wsring_straddle_disjoint, fall through on allow else CDB_E_COLLISION — AC1/2/3/6); #33/#42 logic untouched (AC7)", "depends_on": ["wsring_region_read"]},
  {"name": "e2e_test", "paths": ["tests/test_coord_writeset_ring_e2e_f60.c", "tests/CMakeLists.txt"], "purpose": "deterministic multi-coordinator faultenv end-to-end test (AC1-AC6): disjoint-straddle red->green success, overlap + reconciled-overlap + unreadable-region still rejected, populate-publishes-before-visible; registered via cdb_add_test", "depends_on": ["engine_wiring"]},
  {"name": "docs_status", "paths": ["docs/adr/0004-reconciled-write-set-ring.md", "docs/CHANGELOG.md"], "purpose": "flip ADR-0004 Integration status -> wired and record B1 closed in CHANGELOG (AC10)", "depends_on": ["engine_wiring"]}
]}
```

---

## Return summary

**What (design only — no code emitted):** 4-module decomposition wiring PR#70's ring into the live commit path. One disjoint PART 0 slice in the pager; both call sites collapsed into **one** `src/cdb_db.c` slice (parallel-edit atomicity — same file); separate e2e-test and docs slices.

**Decisions/ADRs:** AD-A PART 0 host = `src/cdb_pager.c::cdb_pager_read_wsring_region` (resolves ideation Q1/R2, fixes AC4 placeholder to the real site name). AD-B caller-owned scratch region read, CRC-validated (ADR-0002 no-heap). AD-C/AD-D reuse existing `ws_from_record` (confirms A2 — no new pass). AD-E fail-closed is the sole admit discipline. ADR-0004 status flip is module `docs_status`.

**STRIDE:** 3 trust boundaries (writer↔reader publish-after-sync; on-disk bytes↔decode as untrusted input; snapshot `hs` consistency) — all fail-closed, proven no-worse-than-current.

**Test + gate status:** not run (design phase). Behavioral gate = mandatory red→green on `test_disjoint_straddle_now_succeeds`; full `ctest` ASan+UBSan under `core-cpu-debug` at implement.

**Site/test-name consistency:** AC4 site placeholder reconciled to `cdb_pager_read_wsring_region`; AC5→`merge_journals`, AC1/2/3/6→`coordinate_commit`, AC7→both — all land inside the manifest modules.

**Gate requests awaiting human approval:** none (no commit/push/PR — all autonomous design work).

**Further-delegation needs:** none — 4 small slices, 1 engineer each, dependency order `wsring_region_read → engine_wiring → {e2e_test, docs_status}`. Two confirm-or-STOP items flagged for the `engine_wiring` engineer (A3 seq+1/same-commit; region-anchor locator form per PR#70) — default-reject/STOP on ambiguity, do not expand scope.