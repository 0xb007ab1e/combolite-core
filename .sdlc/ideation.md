# Requirements Spec — #60 B1: Wire reconciled-write-set ring into the live commit path

## 1. Problem & business outcome
`coordinate_commit` rejects any commit with `CDB_E_COLLISION` whenever the archive `committed_seq` advanced past the transaction's base, **regardless of write-set overlap**. A peer's frequent reconcile advances the sequence, so **disjoint** writers that merely straddle a reconcile are falsely rejected (measured 44–92 false collisions per 2.5 s run with 4 disjoint writers, ≈3–6 % of commits). The reconciled-write-set ring (module + format + unit tests, PR#70) exists but is **not wired** into the engine.

**Outcome:** eliminate disjoint-writer false collisions on the #33 DATA-LOSS-CRITICAL commit path **without weakening first-committer-wins / no-silent-loss**. Measurable: end-to-end case (a) flips from `CDB_E_COLLISION` to success (red→green), while overlap and reconciled-overlap stay rejected; the disjoint-writer false-collision rate on the contention bench drops from the measured 3–6 % toward ~0 where the ring covers the straddle. **SAFETY is the acceptance criterion; throughput is second.**

## 2. Scope & non-goals
**In scope:**
- PART 0 — one new primitive: read the ring region bytes from the **archive snapshot** `hs`, consistent with the committed snapshot the committer sees; fail-closed on absent/torn/CRC-fail/half-published.
- PART 1 — POPULATE in `merge_journals` (inside `cdb_pager_commit`): append each folded tx's write-set keys tagged with the new `committed_seq`; publish-after-sync.
- PART 2 — CONSULT in `coordinate_commit`: replace the blanket `committed_seq`-moved reject (~line 2851) with the ring-gated decision.
- End-to-end deterministic multi-coordinator faultenv test (cases a/b/c).
- ADR-0004 integration-status → wired; `docs/CHANGELOG.md` → B1 closed.

**Non-goals (explicit — do not touch):**
- The ring **module, on-disk format, or its unit tests** (PR#70) — do not re-create or modify.
- The #33 open-path genuine-loss guard (`merge_journals` `slot_in_use && !usable`, `test_multiwriter_open`).
- The #42 bounded wait (`test_coord_bounded_wait_f42`).
- Unrelated models, ring sizing/cap, or any new feature. **If a call site needs more than ADR-0004 describes, STOP and report — do not expand scope.**

## 3. Stakeholders & users
- **Users:** library consumers running multi-writer/multi-coordinator workloads against a shared archive.
- **Owner/sign-off:** maintainer (john.annis@fablabfortsmith.org); the SDLC gate review for this critical path.
- **Downstream roles:** architect (confirms primitive placement & snapshot consistency), engineer (implements), QA/gate (red→green + full ctest).

## 4. Functional requirements
- **FR1 (PART 0):** Provide a primitive that reads the ring region bytes from the archive at the anchor located by `cdb_header_region_find(hs.header, CDB_REGION_FEATURE_WRITESET_RING)`, consistent with snapshot `hs`.
- **FR2 (PART 0 fail-closed):** A region that is absent, torn, half-published (publish-after-sync in flight), or whose CRC does not verify yields "cannot read the ring" — the consult takes the conservative reject (today's behavior).
- **FR3 (PART 1 populate):** During the `merge_journals` apply loop, collect each reconciled tx's write-set keys ((store,entry) data keys + unique-index key-hash keys) and `cdb_wsring_append(seq = new committed_seq)` into the header-anchored region, rooting the anchor via `cdb_header_region_set` on first extend. Single-writer (baton holder).
- **FR4 (PART 1 durability):** Ring entries covering a `committed_seq` are durable **before** that `committed_seq` becomes visible to peers (publish-after-sync, same pager commit).
- **FR5 (PART 2 consult):** When `committed_seq` advanced, read the ring from `hs`, gather this tx's own write-set keys, call `cdb_wsring_straddle_disjoint(base = db->pager.hs.record.committed_seq, current = hs.record.committed_seq, …)`; `*allow == 1` → fall through (ALLOW); else → `CDB_E_COLLISION`.
- **FR6 (fail-closed wiring):** On any incomplete coverage, overflow, absent/torn/old-format region, or error, the commit is rejected (`CDB_E_COLLISION`) — provably no-worse-than-current.
- **FR7 (file integrity):** Every edited file written **whole** (full translation unit, change in place) — never a fragment or diff-as-source; each compiles whole.
- **FR8 (docs):** ADR-0004 "Integration status" flipped to wired; CHANGELOG marks B1 closed.

## 5. Acceptance criteria

AC1: Disjoint writers straddling a peer reconcile — a commit that is `CDB_E_COLLISION` against pre-wiring code SUCCEEDS after wiring (B1 fixed).
    sites: coordinate_commit
    tests: tests/test_coord_writeset_ring_e2e_f60.c::test_disjoint_straddle_now_succeeds

AC2: Overlapping writers (same (store,entry)) straddling a reconcile still return `CDB_E_COLLISION` (detection not relaxed).
    sites: coordinate_commit
    tests: tests/test_coord_writeset_ring_e2e_f60.c::test_overlap_straddle_still_rejected

AC3: Reconciled-overlap (#33 cardinal case) — a writer whose write set was reconciled away between its base and now returns `CDB_E_COLLISION`; and with the ring forced to not-cover the range, the fail-closed path still rejects.
    sites: coordinate_commit
    tests: tests/test_coord_writeset_ring_e2e_f60.c::test_reconciled_overlap_still_rejected

AC4: The PART 0 primitive returns the ring bytes consistent with snapshot `hs` when the region is present and CRC-valid; returns a "cannot read" result for absent/torn/half-published/CRC-fail regions, and that result drives the conservative reject.
    sites: cdb_pager_read_wsring_region (PART 0 primitive, src/cdb_pager.c or src/cdb_header.c)
    tests: tests/test_coord_writeset_ring_e2e_f60.c::test_unreadable_region_forces_reject

AC5: `merge_journals` appends each folded tx's write-set keys tagged with the new `committed_seq`, rooting the anchor on first extend; the entries are durable before the tagged `committed_seq` is visible to a peer committer.
    sites: merge_journals
    tests: tests/test_coord_writeset_ring_e2e_f60.c::test_populate_publishes_before_visible

AC6: The disjoint-straddle commit is proven red→green: it returns `CDB_E_COLLISION` on the pre-wiring commit and SUCCEEDS on the wired commit, while AC2 and AC3 remain rejected on both.
    sites: coordinate_commit
    tests: tests/test_coord_writeset_ring_e2e_f60.c::test_disjoint_straddle_now_succeeds

AC7: #33 (`test_multiwriter_open`) and #42 (`test_coord_bounded_wait_f42`) and the ring unit tests (`test_coord_writeset_ring_f60`, `_cov_f60`) remain green — the genuine-loss guard and bounded wait are untouched.
    sites: coordinate_commit, merge_journals
    tests: tests/test_multiwriter_open, tests/test_coord_bounded_wait_f42

AC8: Full `ctest` is green under `core-cpu-debug` (ASan + UBSan) — no leaks, no UB, no data race on the commit path.

AC9: Every edited file (`src/cdb_db.c`, the PART 0 host `.c`, affected `.h`) is a complete TU that compiles whole; no stray files; no diff-as-source.

AC10: ADR-0004 "Integration status" reads "wired" and `docs/CHANGELOG.md` records B1 closed.

## 6. Data classification
- **Reconciled-write-set ring entries** — `(store, entry)` identifiers, unique-index **key-hash** values, and `committed_seq` tags: **Internal** (engine metadata/structure identifiers, not user record values). No PII/PHI/cardholder data in the ring itself.
- **Archive user records** the engine stores (adjacent, not modified by this change): **classification is caller-determined and may be Restricted** — this change does not read, copy, log, or relocate record *values*; it only records write-set **keys/identifiers**. No change to user-data handling, retention, or residency.
- **No new personal data is collected, logged, or persisted.** No telemetry added.

## 7. Security, privacy & compliance requirements
- **Safety invariant (non-negotiable, #33):** NEVER admit a commit except on a proven covered-and-disjoint decision. A false collision (retryable) is acceptable; a silently-admitted reconciled overlap (data loss) is forbidden. `*allow == 0` on any ambiguity ⇒ reject.
- **Fail-closed / complete mediation:** every unreadable/incomplete-coverage/torn/old-format path rejects; an errored read is a reject, never an admit. The decision is carried solely in `*allow`.
- **Integrity on torn/partial writes:** rely on the ring's per-header/per-entry CRC-32C and publish-after-sync ordering; a half-published region must fail CRC and take the fallback (abuse case: reader racing a writer mid-publish).
- **Abuse/misuse cases to cover in test:** (a) reader sees `committed_seq` advanced but ring not yet durable → must be impossible by ordering, else reject; (b) corrupted/truncated region → reject; (c) overflow/eviction raising `floor_seq` past base → reject; (d) format-version mismatch / absent anchor → reject.
- **Trust boundaries to threat-model in design (architect):** (1) reconciling baton holder (writer) ↔ committer (reader) across the mmap'd archive + fsync ordering — the publish-after-sync boundary; (2) on-disk region bytes ↔ in-memory decode — treat region bytes as untrusted input (CRC/format validation before use); (3) snapshot `hs` consistency boundary — the read must reflect the committed snapshot, not a later/torn state.
- **No new attack surface:** no new endpoint, input channel, network, or secret. No secrets touched; no logging of record values.
- **Regulatory:** none newly in play. This is an in-process storage-engine correctness change; the safety invariant protects data-integrity (durability/no-silent-loss) guarantees callers depend on.

## 8. Assumptions, risks & open questions
- **Assumption (A1):** `coordinate_commit`'s snapshot `hs` (from `cdb_header_open` on the archive) exposes the header to `cdb_header_region_find` and the pager can read region bytes at the anchor consistent with `hs`. *Needs architect confirmation before design is final.*
- **Assumption (A2):** `merge_journals`'s apply loop can enumerate each folded tx's full write-set keys (data keys + unique-index key hashes) without a separate pass. *Confirm during design; if not, STOP and report rather than restructuring the loop.*
- **Assumption (A3):** The existing pager commit raises `committed_seq` and syncs in an order that lets the ring append be made durable in the **same** commit (the `marks_root` pattern). *Confirm.*
- **Risk (R1 — critical):** a bug here is the #33 data-loss class. Mitigation: fail-closed by contract + full ASan/UBSan ctest + mandatory red→green before landing; land only once verified.
- **Risk (R2):** PART 0 primitive placement (`cdb_header.c` vs `cdb_pager.c`) affects snapshot consistency. **Open question (Q1):** which module owns the snapshot-consistent region read? — architect decides; the chosen site name replaces the placeholder in AC4.
- **Open question (Q2):** confirm the final end-to-end test filename/convention (`tests/test_coord_writeset_ring_e2e_f60.c`) and node ids match the project's faultenv test harness (modeled on `test_coord_bounded_wait_f42.c`); engineer refines the tests: ids in §5 to final names.
- **Open question (Q3):** is a dirty-pager condition (`db->pager.dirty`, line 1467) ever concurrent with the consult in a way that affects base `committed_seq`? Flag for design review; default conservative reject if ambiguous.