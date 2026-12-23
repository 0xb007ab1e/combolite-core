# 0025 — Enclave document store at-rest encryption (M27 CR5a)

- **Status:** Proposed (human review)
- **Date:** 2026-12-23
- **Spec:** 1.4 / 4.4 (a store created inside an enclave encrypts every page it writes at rest), 14.2.5 (per-page key version), 14.18.1 (nibblet page domain)
- **Builds on:** [0023](0023-enclave-key-rotation-persistence.md) (per-page key version + retained versions), [0022](0022-kek-envelope-enclave-key-wrapping.md), [0021](0021-enclave-directory-and-catalog.md).
- **Milestone:** M27 gap **CR5, slice a** (the document model). The prerequisite that unblocks G2 (refuse-writes to an overdue enclave) and S3b/S3c (compaction / version retirement over enclave data pages).

## Context

Enclaves (ADR-0021) hold persistent catalog objects whose pages are encrypted
under the enclave's domain key. Until now only the **enclave's own** kind-3
objects (blobs, roots, kv via `tx_put`) were domained; a general **data store**
created *inside* an enclave had no way to exist, so document/relational/vector
data could not be stored encrypted-at-rest under an enclave. CR5 is that path.

A store encrypts at rest when its pages carry a non-zero `domain_id`: the pager's
seal gate encrypts purely on `page_header.domain_id != 0`, resolving the key via
the domain-key callback. The open question was **how a page gets its domain
stamped**. A pager-internal store→domain resolution is unsafe: `store_domain`
does catalog btree reads (`cdb_pager_read`), and the seal runs inside
`cdb_pager_write` with the shared pager scratch — re-entrant pager I/O under the
seal. The established idiom (blob / root / `tx_put`) is **caller-stamp**: the
domain is stamped on the page header at the call site, *before* `cdb_pager_write`,
where catalog I/O is safe.

## Decision

1. **New write API — `cdb_db_create_store_in_enclave(db, name, len, model, enclave_id, &id)`.**
   Fail-closed scope guard: non-document models → `CDB_E_UNSUPPORTED` (this slice
   wires the document model only); `enclave_id == 0` → `CDB_E_INVALID_ARG`; an
   enclave not open in a slot → `CDB_E_SECURITY`. The store's catalog record
   carries `domain_id = enclave_id` (new `cdb_catalog_create_store_domained`).

2. **Caller-stamp helper — `cdb_db_domain_stamp(db, store_id, page_header)`.**
   Resolves the store's domain (`store_domain`) and, when non-zero, stamps
   `domain_id` + the enclave's current `key_version` (both from the I/O-free
   in-memory enclave slot via `domain_page_key`). An enclave store whose enclave
   is not open → `CDB_E_SECURITY` (fail closed). Public stores (domain 0) are
   left untouched — zero cost, identical bytes.

3. **Every page type a document pool writes is stamped at its call site:**
   revision (data) pages in `write_revision`; index nodes via a bound
   `cdb_index.domain_id` + `cdb_index.db` (set with `cdb_index_set_domain` after
   create/open, resolved to a `key_version` in-memory at each node write); the
   per-domain nibblet page via its `P_DOMAIN` field. The doc pool binds its
   head/revs/fts indexes to the store's domain on both the create and the open
   path (from the catalog record's `domain_id`).

4. **Enclave document revisions bypass the shared nibblet (the CR5a fix).** The
   nibblet store (spec 16.1) is a **single, shared, domain-0 (plaintext)**
   structure keyed through one global catalog root. Packing an enclave revision
   there would (a) leak the revision body at rest in a plaintext page, and
   (b) cross the enclave's crash-recovery boundary — a crash mid-insert defers the
   (undecryptable) transaction at recovery, and replaying it once the enclave is
   open re-enters `cdb_nib_put`, which opens the shared nibblet index root; if
   that root page did not survive the crash the apply fails `CDB_E_NOT_FOUND`
   (an apply hook must never fail for a logical reason), so `close` returns
   `-11` rather than an all-or-nothing recovery. Therefore a revision whose store
   has a non-zero domain always takes the **domain-stamped data page** instead of
   the nibblet (`cdb_db_store_domain(...) == 0` guards the nibblet branch).
   Public stores are unchanged (still nibblet-packed).

## Consequences

- Document stores can be created inside an enclave and every page they write —
  data, index, overflow — is AES-256-GCM encrypted at rest under the enclave
  domain key; a reopen without the enclave open cannot read them (fail closed).
- Enclave revisions no longer pack into the shared plaintext nibblet: slightly
  more space per small enclave revision (a data page vs a nibblet slot), in
  exchange for at-rest confidentiality and crash-recovery correctness. Public
  stores keep the nibblet packing unchanged.
- The caller-stamp idiom keeps all catalog/key resolution outside the pager seal,
  preserving the no-reentrant-I/O-under-seal invariant.
- No `cdb_db_config` / `cdb_blob_ref` / on-disk format change for public stores;
  enclave stores reuse the existing `domain_id` / `key_version` page fields.

## Deferred (still open)

- **G2** refuse-writes to an overdue enclave — now unblocked (a domain-write entry
  point exists to guard); **G6** dropped-open, **G7** mirror fall-back.
- **S3b/S3c** compaction re-encryption + version retirement over enclave **data**
  pages (need the scrub-budget walk + the enclave data-page path).
- Relational / vector / time-series models inside an enclave (CR5 slices b+).
- Per-domain nibblet packing for enclave revisions (would restore nibblet space
  efficiency under encryption) — no consumer need yet; the data-page path is
  correct and fail-closed today.

## Gates / evidence

- **Red→green encryption proof** (`test_enclave_document_encrypted_at_rest`):
  reverting `cdb_db_domain_stamp` to a no-op makes the key-absent reopen read
  succeed (plaintext) — the test then fails "must fail closed"; with the stamp it
  is `CDB_E_SECURITY`/`CDB_E_CORRUPT`, and the opened-enclave read matches
  byte-for-byte.
- **Crash sweep** (`test_enclave_document_crash_sweep`): a document insert into an
  enclave pool, crashed at every mutating op across all four fault modes
  (DROP_UNSYNCED / KEEP_PREFIX / TORN / REORDER), recovered with the enclave
  closed then opened, is all-or-nothing (whole document or absent, never a partial
  or corrupt page). This sweep was **red before the nibblet-bypass fix** (`close`
  returned `CDB_E_NOT_FOUND` at a late crash point) and is green after.
- **Public control** (`test_public_document_crash_sweep`): the identical insert
  crash sweep against a plaintext (domain-0) document store, proving the recovery
  path is clean for public stores and isolating the defect to the enclave path.
- Full `core-cpu-debug` suite (ASan+UBSan) green, no regression.
