Code and tests mapped. Writing the spec.

---

# Requirements Spec — combolite-core CRDT coverage ratchet (#18): `src/cdb_crdt.c`

## 1. Problem & business outcome
`src/cdb_crdt.c` (HLC, version-vector, PN-counter, LWW, AWORSet, TS-dedup, durable codecs, wire protocol) carries the correctness guarantees of multi-master replication. Existing `test_crdt.c` exercises the happy paths and the convergence/abuse cases but leaves **NULL-guards, bounded-capacity drops, overflow/truncation rejections, and several branch arms uncovered** — exactly the fail-closed paths that protect against untrusted wire/delta input. Untested error branches are latent regressions: a refactor can silently turn a reject into a crash/OOB and no gate fires.

- **Outcome (measurable):** C **line coverage of `src/cdb_crdt.c` rises toward 100%** and the **#18 coverage ratchet does not regress** (CI coverage delta ≥ 0; the file's covered-line count strictly increases vs. the merge-base). Every CRDT error/edge/NULL branch is pinned by a hermetic unit test.
- **Not** "tests added" — the oracle is the measured coverage increase on this file plus a green suite under ASan/UBSan.

## 2. Scope & non-goals
**In scope**
- ONE new test file `tests/test_cdb_crdt_ratchet.c`, Unity, existing style, registered via a single `cdb_add_test(test_cdb_crdt_ratchet)` line in `tests/CMakeLists.txt`.
- Targeted unit tests over the **pure/exported** functions of `src/cdb_crdt.c` covering the remaining error/edge/branch/NULL/boundary paths (enumerated in §4).
- Explicit negative / abuse-path assertions (NULL in → asserted status/return; oversized/truncated/corrupt input → asserted reject).

**Non-goals**
- **No `src/` behavior change.** Zero diff under `src/`. If a genuine testability/UB seam is unavoidable it MUST be called out as a blocking open question for the architect — not made silently (see §8).
- No edits to `tests/CMakeLists.txt` beyond the `cdb_add_test` line(s).
- No change to any other test file, no coverage work on files other than `src/cdb_crdt.c`.
- No new fixtures requiring disk/network/clock; no benchmark changes; no engine/`cdb_db` integration tests (already covered by `test_crdt.c`).

## 3. Stakeholders & users
- **Consumer:** combolite-core maintainers; the #18 ratchet gate.
- **Downstream roles:** architect (confirms no seam needed / adjudicates any proposed seam), engineer (implements tests), reviewer + CI coverage/ASan gates (sign-off).
- **Sign-off:** #18 ratchet gate PASS (coverage non-regression + file coverage up) and green `combolite-core:test_cdb_crdt_ratchet` under the sanitizer build.

## 4. Functional requirements
Each FR = a group of hermetic Unity tests in the new file pinning specified uncovered branches of the named source function. All pass NULL/out-of-range/oversized/truncated inputs and **ASSERT the returned status or documented post-state**.

- **FR1 HLC edge/NULL branches** — `cdb_hlc_tick` NULL-guard; `cdb_hlc_update` NULL-guard, local-physical-dominant arm, and wall-clock-dominant arm (`pt` from `wall_clock_now` exceeding both local and remote physical).
- **FR2 Version-vector guards & asymmetry** — `cdb_crdt_vector_set` NULL-guard and **full-vector drop** (`count == CDB_CRDT_MAX_PEERS`, new peer silently not added); `cdb_crdt_vector_get` NULL `v` and NULL `out`; `cdb_crdt_vector_compare` NULL-guard and both peer-asymmetry arms (peer present in `a` not `b`, and in `b` not `a`); `cdb_crdt_vector_merge` NULL-guard, full-vector drop, and the HLC-greater update arm.
- **FR3 PN-counter guards** — `cdb_pn_counter_init` NULL; `cdb_pn_counter_inc`/`_dec` NULL-guard and `peer_idx >= CDB_CRDT_MAX_PEERS` out-of-range no-op; `cdb_pn_counter_val` NULL → 0; `cdb_pn_counter_merge` NULL-guard.
- **FR4 LWW merge error paths** — `cdb_crdt_lww_merge` `count_out == NULL` → `CDB_E_INVALID_ARG`; `CDB_E_BUFFER_TOO_SMALL` from the **first pass** (`cap_out` exhausted on A-winners) and from the **second pass** (`cap_out` exhausted on B-only fields).
- **FR5 Link & TS unit branches** — `cdb_crdt_link_resolve` both-tombstoned → 0 and the alive-`b`/tombstoned-`a` arm; `cdb_crdt_ts_same_point` direct equal-true plus each-field-differs (series_id, ts, peer_id) false arms.
- **FR6 Delta-validate lower bound & accept** — `cdb_crdt_delta_validate` NULL → `CDB_E_INVALID_ARG`; **base op below `CDB_OP_INSERT`** (base `0`) → `CDB_E_MALFORMED` (distinct from the existing `> CDB_OP_UNLINK` case); a well-formed delta → `CDB_OK`.
- **FR7 Durable codec guards** — `cdb_crdt_hlc_encode` NULL `out` no-op; `cdb_crdt_hlc_decode` NULL `in` → zeroed HLC; `cdb_crdt_pn_encode` NULL `c` and NULL `len` → `CDB_E_INVALID_ARG`; `cdb_crdt_pn_decode` NULL `in` and NULL `c` → `CDB_E_INVALID_ARG`.
- **FR8 Wire-protocol guards & bounds** — `cdb_crdt_handshake_encode` NULL `v`/`buf`/`len` → `CDB_E_INVALID_ARG`; `cdb_crdt_handshake_decode` NULL-guards, `count > CDB_CRDT_MAX_PEERS` → `CDB_E_OVERFLOW`, and the second truncation check (`len < 10 + count*28`) → `CDB_E_TRUNCATED`; `cdb_crdt_slice_encode` NULL `len`, `count>0 && recs==NULL` → `CDB_E_INVALID_ARG`, and a zero-length-payload record (no `memcpy`) encoding cleanly; `cdb_crdt_slice_decode` NULL-guards, the `recs==NULL && cap<nrecs` size-probe → `CDB_E_BUFFER_TOO_SMALL`, the `off+37+dlen > len` payload-truncation → `CDB_E_TRUNCATED`, and the record-beyond-`cap` skip arm.
- **FR9 Registration & hygiene** — new file registered by one `cdb_add_test` line; tests hermetic (no disk/network/clock/shared-mutable-state), every local initialized at declaration, every pointer guarded before deref, deterministic, order-independent.

## 5. Acceptance criteria
Behavioral ACs assert a concrete return/post-state of the named source function. `sites` = the new Unity test function the diff adds (the change's implementing site); `tests` = the ctest node id of the new binary (one executable → one node). Source function under test is named in the criterion prose. Architect/engineer refine names.

AC1: `cdb_hlc_tick(NULL, w)` and `cdb_hlc_update(NULL, r, w)` return without deref; `cdb_hlc_update` hits both the local-physical-dominant and wall-clock-dominant arms with asserted resulting `{physical,logical}`.
    sites: test_ratchet_hlc_edges
    tests: combolite-core:test_cdb_crdt_ratchet

AC2: `cdb_crdt_vector_set(NULL,…)` is a no-op; setting a 33rd distinct peer on a full vector leaves `count == CDB_CRDT_MAX_PEERS` and the peer absent (asserted via `cdb_crdt_vector_get` → `CDB_E_NOT_FOUND`).
    sites: test_ratchet_vector_set_guard_and_full
    tests: combolite-core:test_cdb_crdt_ratchet

AC3: `cdb_crdt_vector_get(NULL,id,&out)` and `cdb_crdt_vector_get(&v,id,NULL)` both return `CDB_E_INVALID_ARG`.
    sites: test_ratchet_vector_get_null
    tests: combolite-core:test_cdb_crdt_ratchet

AC4: `cdb_crdt_vector_compare` returns `CDB_CRDT_CMP_EQUAL` on either operand NULL; a peer present only in `a` (counter>0) yields `CDB_CRDT_CMP_DOMINATES`, present only in `b` yields `CDB_CRDT_CMP_DOMINATED`.
    sites: test_ratchet_vector_compare_asymmetry
    tests: combolite-core:test_cdb_crdt_ratchet

AC5: `cdb_crdt_vector_merge` is a no-op on either operand NULL; merging a `src` whose shared peer has a strictly greater HLC updates `dest`'s HLC; merging a new peer into a full `dest` leaves it unchanged (drop arm).
    sites: test_ratchet_vector_merge_guard_hlc_full
    tests: combolite-core:test_cdb_crdt_ratchet

AC6: `cdb_pn_counter_init(NULL)` no-op; `cdb_pn_counter_inc/_dec` on NULL or `peer_idx == CDB_CRDT_MAX_PEERS` leave value unchanged; `cdb_pn_counter_val(NULL) == 0`; `cdb_pn_counter_merge` with any NULL operand is a no-op.
    sites: test_ratchet_pn_counter_guards
    tests: combolite-core:test_cdb_crdt_ratchet

AC7: `cdb_crdt_lww_merge` returns `CDB_E_INVALID_ARG` when `count_out==NULL`, and `CDB_E_BUFFER_TOO_SMALL` when `cap_out` is exhausted in the first pass (A-winners) and separately in the second pass (B-only fields).
    sites: test_ratchet_lww_merge_errors
    tests: combolite-core:test_cdb_crdt_ratchet

AC8: `cdb_crdt_link_resolve` returns 0 when both tokens are tombstoned, and exercises the tombstoned-`a`/alive-`b` arm with the asserted add-wins result.
    sites: test_ratchet_link_resolve_branches
    tests: combolite-core:test_cdb_crdt_ratchet

AC9: `cdb_crdt_ts_same_point` returns true for identical `(series_id,ts,peer_id)` and false when each of the three fields differs in isolation.
    sites: test_ratchet_ts_same_point
    tests: combolite-core:test_cdb_crdt_ratchet

AC10: `cdb_crdt_delta_validate(NULL)` → `CDB_E_INVALID_ARG`; a base op of `0` (below `CDB_OP_INSERT`) → `CDB_E_MALFORMED`; a well-formed delta → `CDB_OK`.
    sites: test_ratchet_delta_validate_bounds
    tests: combolite-core:test_cdb_crdt_ratchet

AC11: `cdb_crdt_hlc_encode(h,NULL)` no-op; `cdb_crdt_hlc_decode(NULL)` returns a zeroed HLC; `cdb_crdt_pn_encode`/`_decode` return `CDB_E_INVALID_ARG` on their NULL `c`/`len`/`in` arguments.
    sites: test_ratchet_durable_codec_guards
    tests: combolite-core:test_cdb_crdt_ratchet

AC12: `cdb_crdt_handshake_encode` returns `CDB_E_INVALID_ARG` on NULL `v`/`buf`/`len`; `cdb_crdt_handshake_decode` returns `CDB_E_INVALID_ARG` on NULL args, `CDB_E_OVERFLOW` when decoded `count > CDB_CRDT_MAX_PEERS`, and `CDB_E_TRUNCATED` when `len < 10 + count*28`.
    sites: test_ratchet_handshake_guards_bounds
    tests: combolite-core:test_cdb_crdt_ratchet

AC13: `cdb_crdt_slice_encode` returns `CDB_E_INVALID_ARG` on NULL `len` and on `count>0 && recs==NULL`, and encodes a zero-length-payload record cleanly; `cdb_crdt_slice_decode` returns `CDB_E_INVALID_ARG` on NULL args, `CDB_E_BUFFER_TOO_SMALL` on the `recs==NULL && cap<nrecs` size-probe, `CDB_E_TRUNCATED` on an `off+37+dlen > len` payload overrun, and skips records beyond `cap` without OOB write (ASan/UBSan clean).
    sites: test_ratchet_slice_guards_bounds
    tests: combolite-core:test_cdb_crdt_ratchet

AC14 (process): the new file is registered by exactly one added `cdb_add_test(test_cdb_crdt_ratchet)` line; no other `tests/CMakeLists.txt` change; no change under `src/`. Oracle: `git diff --stat` shows only `tests/test_cdb_crdt_ratchet.c` (added) and the single CMakeLists line; `src/` diff is empty.

AC15 (process/coverage): the #18 ratchet gate PASSes — repo coverage does not regress and covered-line count for `src/cdb_crdt.c` strictly increases vs. the merge-base. Oracle: the CI coverage gate's measured delta for the file is positive and overall delta ≥ 0.

AC16 (process): `combolite-core:test_cdb_crdt_ratchet` passes under the project's sanitizer (ASan/UBSan) build with zero warnings under `${CDB_WARNINGS}`. Oracle: ctest green for that node in the sanitizer config; clean compile.

## 6. Data classification
- Test inputs are **synthetic, in-memory** CRDT structs/byte buffers (HLC timestamps, counters, wire frames). **Public/internal**; no PII/PHI/cardholder/restricted data; no production data; nothing persisted beyond the build dir. Classification forces no special handling beyond "no real data in tests" (already satisfied).

## 7. Security, privacy & compliance requirements
- **Abuse/misuse focus is the point of the work:** the untrusted-input boundary is the delta/wire decoder surface (`cdb_crdt_delta_validate`, `cdb_crdt_slice_decode`, `cdb_crdt_handshake_decode`, `cdb_crdt_pn_decode`). ACs 10–13 assert **fail-closed** on malformed/truncated/oversized/NULL input: a typed error status, never a crash, hang, or OOB read/write (CWE-20/125/190/476; master §4 abuse-path + adversarial-testing mandate).
- **Trust boundary to (re)confirm in design:** peer→peer wire frames and imported deltas crossing into the local store. This spec only adds coverage; it introduces no new boundary. Flag for the architect: confirm these decoder tests adequately represent the wire trust boundary already in `docs/security/threat-model.md`; no new threat-model entry expected.
- **No authz/secret surface** touched; no regulatory regime (GDPR/HIPAA/PCI) in play — pure-function unit tests over an embedded library.
- **Determinism/hermeticity** (master §4): tests must be hermetic and reproducible (no clock/network/RNG), so the gate is a trustworthy oracle.

## 8. Assumptions, risks & open questions
- **[Assumption]** All §4 target functions are exported/non-static and reachable from the test TU via `combolite/cdb_crdt.h` + internal `cdb_crdt.h` (confirmed: `cdb_crdt_ts_same_point` + `cdb_crdt_ts_point` live in `src/cdb_crdt.h`, already included by `test_crdt.c`). → **no testability seam expected; `src/` diff MUST be empty.**
- **[Risk]** A target branch proves unreachable without a source seam (e.g. a guard a caller makes impossible). **Mitigation / gate:** do NOT edit `src/` silently — surface it as a blocking open question; the architect decides seam-vs-leave-uncovered. Any seam is a separate, justified change. (Resolves the §2 non-goal vs. the idea's "unless a genuine seam is needed" caveat.)
- **[Risk]** The full-vector drop (AC2) and full-dest merge drop (AC5) require constructing a 32-peer vector — ensure the fixture builds it deterministically at declaration and asserts the pre-drop `count`.
- **[Open question — architect]** Is per-AC test granularity wanted at the **ctest** level (it only sees one binary per executable), or is the single `combolite-core:test_cdb_crdt_ratchet` node with per-AC Unity `RUN_TEST` functions the accepted trace granularity? Spec assumes the latter (matches repo convention). If finer traceability is required, that is a tests-harness decision, not a src change.
- **[Open question — ratchet policy]** #18 measures **line** coverage (per the idea). Confirm whether branch coverage is also ratcheted on this file; if so, ACs already target branch arms, but the gate threshold/metric should be stated by the gate owner.