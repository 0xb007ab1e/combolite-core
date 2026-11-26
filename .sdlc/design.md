I have full ground truth. All 13 behavioral target branches are reachable from the public/internal headers with no source seam — confirming the spec's core assumption (empty `src/` diff). Here's the design.

---

# Design — combolite-core CRDT coverage ratchet (#18): `src/cdb_crdt.c`

## 1. Nature of the change
Brownfield, **test-only** increment. Zero `src/` diff. Deliverable: one new hermetic Unity TU `tests/test_cdb_crdt_ratchet.c` + one `cdb_add_test(test_cdb_crdt_ratchet)` registration line. No new runtime component, no new trust boundary, no API surface. The "architecture" is the test TU's structure and the mapping of each uncovered branch to a named, deterministic Unity site.

## 2. Components & interfaces

**System under test (unchanged):** the pure/exported functions of `src/cdb_crdt.c`, reached via:
- `combolite/cdb_crdt.h` (public: HLC, vector, PN-counter, LWW, link, delta-validate, codecs, wire).
- `src/cdb_crdt.h` (internal: `cdb_crdt_ts_point` + `cdb_crdt_ts_same_point`).
- `src/cdb_journal.h` (base-op constants `CDB_OP_INSERT=1`, `CDB_OP_UNLINK=6` — for delta bounds).

**New component:** `tests/test_cdb_crdt_ratchet.c` — a single ctest node `combolite-core:test_cdb_crdt_ratchet` with a Unity `main()` that `RUN_TEST`s 13 behavioral sites. No DB/pager/faultenv fixture (unlike `test_crdt.c`) — all targets are pure functions over in-memory structs/byte buffers. Include set mirrors `test_crdt.c`: `unity.h`, `combolite/cdb_crdt.h`, `cdb_db.h` (pulled by internal header), `cdb_crdt.h`, plus `cdb_journal.h` for op constants, `string.h`, `stdint.h`.

**Site → AC → function-under-test → uncovered branch(es):**

| Site (Unity fn) | AC | Target fn | Branch(es) pinned |
|---|---|---|---|
| `test_ratchet_hlc_edges` | AC1 | `cdb_hlc_tick`, `cdb_hlc_update` | NULL-guards; `update` local-physical-dominant arm (`else if pt==physical`→`logical++`); wall-clock-dominant `else` arm (`pt>both`→`logical=0`) |
| `test_ratchet_vector_set_guard_and_full` | AC2 | `cdb_crdt_vector_set` | NULL-guard; full-vector drop (`count==32`, 33rd peer not added; verified via `vector_get`→`CDB_E_NOT_FOUND`) |
| `test_ratchet_vector_get_null` | AC3 | `cdb_crdt_vector_get` | NULL `v`, NULL `out` → `CDB_E_INVALID_ARG` |
| `test_ratchet_vector_compare_asymmetry` | AC4 | `cdb_crdt_vector_compare` | NULL-guard→`EQUAL`; peer only-in-`a` (ctr>0)→`DOMINATES`; only-in-`b`→`DOMINATED` |
| `test_ratchet_vector_merge_guard_hlc_full` | AC5 | `cdb_crdt_vector_merge` | NULL-guard; shared-peer HLC-greater update arm; full-dest new-peer drop arm |
| `test_ratchet_pn_counter_guards` | AC6 | `cdb_pn_counter_init/_inc/_dec/_val/_merge` | NULL no-ops; `peer_idx==32` out-of-range no-op; `val(NULL)==0`; merge NULL-guard |
| `test_ratchet_lww_merge_errors` | AC7 | `cdb_crdt_lww_merge` | `count_out==NULL`→`INVALID_ARG`; first-pass `cap_out` exhaustion; second-pass (B-only) exhaustion → `BUFFER_TOO_SMALL` |
| `test_ratchet_link_resolve_branches` | AC8 | `cdb_crdt_link_resolve` | both-tombstoned→0; tombstoned-`a`/alive-`b` add-wins arm |
| `test_ratchet_ts_same_point` | AC9 | `cdb_crdt_ts_same_point` | equal→true; each of series_id/ts/peer_id differing→false |
| `test_ratchet_delta_validate_bounds` | AC10 | `cdb_crdt_delta_validate` | NULL→`INVALID_ARG`; base `0 < CDB_OP_INSERT`→`MALFORMED`; well-formed→`CDB_OK` |
| `test_ratchet_durable_codec_guards` | AC11 | `cdb_crdt_hlc_encode/_decode`, `cdb_crdt_pn_encode/_decode` | `hlc_encode(NULL out)` no-op; `hlc_decode(NULL)`→zeroed; pn `c`/`len`/`in` NULL→`INVALID_ARG` |
| `test_ratchet_handshake_guards_bounds` | AC12 | `cdb_crdt_handshake_encode/_decode` | encode NULL `v`/`buf`/`len`→`INVALID_ARG`; decode NULL-guards; `count>32`→`OVERFLOW`; `len<10+count*28`→`TRUNCATED` |
| `test_ratchet_slice_guards_bounds` | AC13 | `cdb_crdt_slice_encode/_decode` | encode NULL `len`, `count>0&&recs==NULL`→`INVALID_ARG`, zero-len-payload clean; decode NULL-guards, `recs==NULL&&cap<nrecs` probe→`BUFFER_TOO_SMALL`, `off+37+dlen>len`→`TRUNCATED`, record-beyond-`cap` skip arm (no OOB) |

## 3. Data flows
In-process only. Each site: construct synthetic struct/byte-buffer at declaration → call SUT → `TEST_ASSERT_*` the returned status and documented post-state. No disk, network, clock, RNG, or shared mutable state. For decode tests, well-formed frames are built with `cdb_store_*`/`cdb_crdt_*_encode` (reusing the project's big-endian codecs) then mutated for the reject path — keeps fixtures self-checking and endian-correct.

## 4. Trust boundaries — STRIDE
No **new** boundary. These tests *harden evidence for the existing* peer→peer wire / imported-delta decode boundary already recorded in `docs/security/threat-model.md`. The decode functions (`delta_validate`, `slice_decode`, `handshake_decode`, `pn_decode`) are the untrusted-input surface; the ratchet pins their fail-closed arms.

| STRIDE | Boundary concern | Pinned by (fail-closed assertion) |
|---|---|---|
| **T**ampering / malformed | corrupt/oversized op or length | AC10 base-range reject; AC13 `TRUNCATED` on payload overrun |
| **I**nfo disclosure (OOB read) | attacker count/len drives read past buffer (CWE-125) | AC12 `len<10+count*28`→`TRUNCATED`; AC13 `off+37+dlen>len`→`TRUNCATED`, beyond-`cap` skip (ASan/UBSan clean) |
| **D**enial of service | oversized `count`/len (CWE-190) | AC12 `count>32`→`OVERFLOW`; AC13 size-probe→`BUFFER_TOO_SMALL` |
| **E**levation / crash | NULL deref on degenerate input (CWE-476) | AC1/3/6/11/12/13 NULL-guards → typed status, never deref |
| **S**poofing/**R**epudiation | n/a (no identity/audit in these pure fns) | — out of scope |

Oracle per master §4 adversarial mandate: every decode reject returns its *typed* error (never crash/hang/garbage), proven green under the project ASan/UBSan build (AC16).

## 5. Key ADR decisions

- **ADR-1 — No source seam; `src/` diff MUST be empty.** All 13 target branches are reachable through the public + internal headers with ordinary inputs (NULL, a 32-peer vector, a cap-1 decode over a 2-record frame, a base-0 op). Verified against the current source. The spec's §8 blocking open-question ("branch unreachable without a seam") is **resolved: no seam needed.** Decision stands unless the engineer finds a specific branch provably unreachable → then STOP and return it as a gate request, never edit `src/` silently.
- **ADR-2 — One ctest node, per-AC Unity `RUN_TEST` sites.** ctest sees one binary per executable; finer traceability lives at the Unity-function level (resolves §8 open question — matches repo convention, e.g. `test_crdt.c`). Site names are fixed verbatim to the spec `sites:` lines so the behavioral gate's named-site traceability lines up.
- **ADR-3 — No DB fixture.** Targets are pure functions; omit the `cdb_db`/pager/faultenv scaffold of `test_crdt.c` to keep the TU hermetic, fast, and free of incidental coverage noise. Build decode fixtures via the library's own big-endian codecs for correctness.
- **ADR-4 — Gate-friction hygiene baked into the TU.** Every local initialized at declaration; every pointer guarded before deref; NULL/negative paths pass NULL/out-of-range then ASSERT the returned status; explicit negative/abuse sites. One `cdb_add_test` line only; no other `tests/CMakeLists.txt` change. Satisfies AC14/AC16 `${CDB_WARNINGS}`-clean compile.
- **ADR-5 — Single engineer slice.** The deliverable is one test file plus one registration line in a shared `CMakeLists.txt`; it cannot be split without violating parallel-edit atomicity on that file. Decomposed as a single module.

## 6. Test / gate status
Design-time only — no code written. Gates to satisfy at implement→done: `combolite-core:test_cdb_crdt_ratchet` green under sanitizer (AC16); `git diff --stat` shows only the added test file + one CMake line, empty `src/` diff (AC14); #18 ratchet gate — `src/cdb_crdt.c` covered-line count strictly up, overall delta ≥ 0 (AC15).

## 7. Gate requests awaiting human approval
None. Design/scaffold only; no commit/push/PR/merge performed. (Conditional: if the engineer proves any one branch unreachable without a source seam, that becomes a gate request for the coordinator — ADR-1.)

## 8. Further-delegation needs
None. Single small module → one engineer.

---

```json
{"modules": [
  {"name": "crdt_ratchet_tests", "paths": ["tests/test_cdb_crdt_ratchet.c", "tests/CMakeLists.txt"], "purpose": "Hermetic Unity TU raising C line coverage of src/cdb_crdt.c toward 100% by pinning the remaining NULL/error/edge/branch and decoder fail-closed arms. 13 RUN_TEST sites matching the AC site names verbatim: test_ratchet_hlc_edges, test_ratchet_vector_set_guard_and_full, test_ratchet_vector_get_null, test_ratchet_vector_compare_asymmetry, test_ratchet_vector_merge_guard_hlc_full, test_ratchet_pn_counter_guards, test_ratchet_lww_merge_errors, test_ratchet_link_resolve_branches, test_ratchet_ts_same_point, test_ratchet_delta_validate_bounds, test_ratchet_durable_codec_guards, test_ratchet_handshake_guards_bounds, test_ratchet_slice_guards_bounds. Register with exactly one cdb_add_test(test_cdb_crdt_ratchet) line after line 184 (test_crdt); no other CMakeLists change; zero src/ diff.", "depends_on": []}
]}
```