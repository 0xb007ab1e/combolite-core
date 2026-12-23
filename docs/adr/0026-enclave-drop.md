# 0026 — Enclave drop (mark-only) (M27 G6)

- **Status:** Proposed (human review)
- **Date:** 2026-12-23
- **Spec:** 12.8 / 14.3.4 (the enclave directory record and its lifecycle).
- **Builds on:** [0021](0021-enclave-directory-and-catalog.md) (enclave directory + the open-from-record path and its refuse-open guard).
- **Milestone:** M27 gap **G6** (open must refuse a dropped enclave). The drop primitive that makes that guard reachable, plus the G7 coverage it unblocks.

## Context

The open-from-record path (`db_open_enclave_catalog_in`, ADR-0021) already
carried a guard — a record whose `flags` has `CDB_ENCLAVE_DROPPED` set is
refused with `CDB_E_NOT_FOUND` — but nothing ever *set* that flag: there was no
drop API, so the guard was unreachable and untested (G6). The directory record's
`flags` field is already encoded/decoded (`encode_enclave` / `decode_enclave`),
so the on-disk format already supports the dropped state; only the behaviour was
missing.

## Decision

1. **New API — `cdb_db_drop_enclave(db, enclave_id)` → `cdb_catalog_drop_enclave(cat, id)`.**
   Read-modify-write of the directory record (mirroring
   `cdb_catalog_add_enclave_key_version`): read the record, set
   `CDB_ENCLAVE_DROPPED`, re-encode and `write_record`, one commit via
   `finish_archive_op`. Enclaves are keyed by ID only (no name), so — unlike
   `cdb_catalog_drop_store` — there is no name key to remove.
2. **Mark-only; no page reclaim.** The record and its ID are retained (IDs are
   never reused — spec 4.12). The enclave's data and root pages are **not**
   reclaimed here; that walk is deferred to the same block as S3b compaction
   (it needs the scrub-budget walk over enclave data pages). A dropped enclave's
   pages stay encrypted on disk, unreachable because open refuses the record.
3. **Logically absent at the open boundary.** `cdb_db_open_enclave` refuses a
   dropped enclave (the now-reachable guard); a repeat `cdb_db_drop_enclave`
   returns `CDB_E_NOT_FOUND`. On a successful drop any open in-memory slot is
   **wiped** (`cdb_crypto_wipe`), so later writes to the domain fail closed
   (`domain_page_key` → `CDB_E_SECURITY`).
4. **No master key required.** Drop updates only the public record fields
   (`flags`), round-tripping the opaque wrapped-key bytes without touching key
   material, so it works without the master key + salt.
5. **`cdb_catalog_get_enclave` is left unfiltered** (it still returns a dropped
   record with the flag set). The security-relevant absence is enforced at the
   *open* boundary, which carries its own guard; the low-level catalog read is
   not a trust boundary and filtering it would ripple into the create-collision
   and recovery paths for no gain. Minimal slice.

## Alternatives considered

- **Build full reclaim now (free the enclave's pages on drop).** Rejected for
  this slice: it needs the enclave-data scrub walk that S3b/S3c will add, and
  drop's value (logical absence + the reachable guard) does not depend on it.
- **Filter dropped in `cdb_catalog_get_enclave`** (as a defence-in-depth echo of
  the open guard). Deferred: the open path is the boundary that matters, and
  filtering the shared read would touch create-collision detection.
- **CMBQL `DROP ENCLAVE` grammar.** Deferred — the one-operand mutation grammar
  (ADR-0021) can bind this later; the C API is the primitive G6 needs.

## Consequences

- G6 is now a genuine red→green guard: with the guard disabled, opening a
  dropped enclave returns `CDB_OK` instead of `CDB_E_NOT_FOUND` (proven by
  temporarily neutering the guard — the no-unproven-guard discipline).
- A **drop crash sweep** (new write sequence) crashes at every mutating op in
  every fault mode (incl. REORDER) with the enclave pre-created; recovery sees
  the enclave either intact-and-openable or fully-dropped, never torn — the
  record's own primary/mirror pages keep the in-place update all-or-nothing.
- G7 (enclave directory-record mirror fall-back) is testable alongside: a
  damaged catalog **body** index root still serves the enclave record from the
  **mirror** tree (`get_either` body→mirror), with a both-roots-damaged control
  proving the mirror carried the read.
- Pre-1.0 behaviour addition; no format or ABI change (the `flags` field and the
  guard already existed). No `binding.py` change (no config struct field added).

## Deferred

- Page reclaim / space recovery for a dropped enclave (with S3b compaction).
- Defence-in-depth filtering of dropped records in `cdb_catalog_get_enclave`.
- CMBQL `DROP ENCLAVE` grammar binding.
