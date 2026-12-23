# 0027 — Refuse writes to an overdue enclave (M27 G2)

- **Status:** Proposed (human review)
- **Date:** 2026-12-23
- **Spec:** 12.4 / 14.3.4 (the enclave rotation policy and its overdue response).
- **Builds on:** [0025](0025-enclave-document-store-at-rest.md) (the enclave document write path — the writes there now exist to guard), [0023](0023-enclave-key-rotation-persistence.md) (rotation persistence), [0021](0021-enclave-directory-and-catalog.md) (the rotation policy + the refuse-open response).
- **Milestone:** M27 gap **G2** (refuse writes to an overdue enclave), unblocked by CR5a.

## Context

An enclave's directory record carries a rotation policy (14.3.4): an interval and
an **overdue response** on the scale **1 warn / 2 refuse-writes / 3 refuse-open**.
G1/G3 already refuse to *open* an overdue response-3 enclave
(`db_open_enclave_catalog_in`). G2 is the middle tier: an overdue enclave whose
response is **2 (refuse-writes)** — or the stricter 3, once already open — must
reject writes while still serving reads. Until CR5a (ADR-0025) there was no
enclave data-store write path, so the guard had nothing to protect; now there is.

Two constraints shaped the design:

1. **The guard must not run in the apply hook.** Every enclave page write is
   stamped by `cdb_db_domain_stamp`, but that runs inside `write_revision` →
   `commit_revision` → **apply**, which also replays during recovery. The apply
   hook must never fail for a logical reason (a validly-committed write must
   replay even if the enclave has since gone overdue). So the guard belongs at the
   **write-operation entry, before staging**, not at the page stamp.
2. **Overdue must be clearable.** `rotate_last` was stamped only at create;
   `cdb_catalog_add_enclave_key_version` never reset it (the create comment even
   says "creation time *until the first rotation*" — the reset was never wired).
   Without a reset, refuse-writes is a permanent trap: rotating the key, the
   intended remediation, would not clear it.

## Decision

1. **Guard at the single staging chokepoint.** All four document mutations
   (`cdb_doc_insert` / `replace` / `patch` / `delete`) funnel through `tx_pool`,
   which is staging-only (it requires `db->in_tx` and is never on the apply path).
   After it resolves the pool, it rejects the write with `CDB_E_SECURITY` when the
   store's enclave refuses writes — before any page is staged.
2. **Cheap, I/O-free overdue check.** The open enclave's rotation policy
   (`rotate_last`, `rotate_interval`, `rotate_overdue`) is **cached in the
   in-memory slot** at open/create, so `cdb_db_enclave_writes_refused(db, domain)`
   is a slot read + one monotonic `cdb_coord_clock` call — no catalog I/O on the
   write path (Speed). It returns true iff the rotation is overdue **and** the
   effective response is **>= 2**. A public store (domain 0) or a raw attached
   domain (no policy, interval 0) is never refused.
3. **Rotation clears overdue (remediation + the latent-trap fix).**
   `cdb_catalog_add_enclave_key_version` now takes `now_ns` and restamps
   `info.rotate_last` in the same record commit; `db_rotate_enclave_key_in` passes
   the monotonic clock and updates the in-memory slot's `rotate_last` after the
   swap. So **refuse-writes → rotate key → writes resume**, durably across a reopen.
4. **Shared overdue helpers.** `effective_rotation_interval_ns`,
   `effective_overdue_response`, and `rotation_is_overdue` are factored out so the
   record-based open guard and the slot-based write guard share one definition
   (no divergent copies of the policy logic).

Reads are never gated — only staging writes.

## Alternatives considered

- **Guard in `cdb_db_domain_stamp`** (the shared per-page write stamp). Rejected:
  it runs in the apply hook, so a logical refusal there would fail recovery replay
  of an already-committed write.
- **Guard at each of the four doc entries** instead of `tx_pool`. Equivalent in
  reach but four sites to keep in step; `tx_pool` is the one shared staging point.
- **Re-read the record per write** for the overdue check. Rejected on Speed —
  catalog btree I/O on the hot write path; the slot cache is exact and free.
- **Leave `rotate_last` unreset** (guard only). Rejected: refuse-writes would be a
  one-way trap with no wired remediation (the user chose guard + reset).

## Consequences

- An overdue response-2 (or open response-3) enclave rejects every document write
  with `CDB_E_SECURITY`; reads still succeed; rotating the key resumes writes,
  and the clearance survives a reopen.
- No new write sequence (the guard only refuses, pre-staging), so no new crash
  sweep; the `rotate_last` reset rides the existing rotation commit, already
  covered by `test_enclave_rotate_crash_sweep` (all-or-nothing).
- Gates (test_enclave_store): `test_enclave_overdue_refuses_writes` — red→green on
  the guard (neutered → overdue write returns OK), on the in-memory reset
  (neutered → in-session resume stays refused), and on the catalog reset (neutered
  → reopened enclave reads overdue again); `test_enclave_overdue_warn_allows_writes`
  pins the response threshold (warn still writes). Full suite 181/181
  (core-cpu-debug, ASan+UBSan).
- Pre-1.0 behaviour addition; no on-disk format change (the policy fields already
  existed). `cdb_catalog_add_enclave_key_version` gains a `now_ns` parameter (one
  internal caller). No `binding.py` change (no config struct field).

## Deferred

- Refuse-writes enforcement for non-document models in an enclave (CR5 slices b+;
  the write surface does not exist yet).
- A write-time *warning* signal for response 1 (today warn is a no-op at the write
  boundary; surfacing it is an observability concern, not fail-closed security).
