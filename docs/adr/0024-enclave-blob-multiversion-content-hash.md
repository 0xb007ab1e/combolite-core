# 0024 — Enclave blob multi-version content hash (M27 S3a)

- **Status:** Superseded by [0028](0028-enclave-blob-hash-version-independent.md) (the per-version blob hash pinned the writing version and blocked compaction; replaced by a stable, version-independent blob-hash key)
- **Date:** 2026-12-21
- **Spec:** 12.4 (key rotation — "a lookup computes the tag or hash under every version still in use"), 12.2 (unsalted subkeys), 14.2.5 (per-page key version)
- **Builds on:** [0023](0023-enclave-key-rotation-persistence.md) (S1 — per-page key version + retained versions), [0022](0022-kek-envelope-enclave-key-wrapping.md), [0019](0019-aes-key-wrap-for-enclave-keys.md).
- **Milestone:** M27 gap S3, **slice a** (the one surface wired today). S3b/S3c deferred (below).

## Context

After S1 (ADR-0023) enclave pages decrypt across a key rotation, but a **keyed
content hash** written under the old key version still verifies under the *current*
subkey. The one such surface wired today is the **blob store**: an enclave blob's
content hash is an **HMAC-SHA-256 keyed by the enclave content-hash subkey**
(`CDB_SUBKEY_CONTENT_HASH`, spec 12.2), stored in `cdb_blob_ref.hash`. `get_enclave_hash_key`
returned only the *current* version's subkey, so after a rotation a blob written
under the old version failed HMAC verification on read (`CDB_E_CORRUPT`) — silent,
latent data loss for any enclave that rotates its key.

Spec 12.4: "values made with the old version's unsalted subkeys record that version
… until compaction has re-made them under the new version, a lookup computes the tag
or hash under **every version still in use**."

The other keyed surfaces named by 12.4 are **not wired yet** and so have no provable
test today: index tags / sealed references (`CDB_SUBKEY_INDEX` is derived but has no
consumer), joined-store links (joined stores are a later milestone), and enclave
**data** pages (no production data model writes `domain_id > 0` pages — the CR5
per-model deferral, the same block as G2 refuse-writes). Building their multi-version
lookup now would be an unprovable guard (testing mandate).

## Decision

Resolve the blob's content-hash subkey by the **version the blob recorded**, rather
than trying every version. S1 already stamps each page's `key_version`; a blob's
pages all share the version in force when it was written, so:

1. **Stamp blob pages with the enclave key version.** `cdb_blob_writer` gains
   `key_version`; `db_blob_write_begin_in` sets it from the enclave's current version
   (0 for a public store); the blob page writes stamp `t.key_version`.
2. **Read under the recorded version.** `db_blob_read_begin_in` peeks the blob's first
   page header (authenticated-not-encrypted, so no key needed) to recover its
   `key_version`, then `enclave_hash_key_for_version` yields the matching content-hash
   subkey — the live slot's cached subkey for the current version, else derived from
   that version's retained raw key in `kver[]` (ADR-0023) — and the HMAC is verified
   under it. A version the enclave no longer holds fails closed (`CDB_E_SECURITY`); a
   public store or an empty blob needs no versioning.

Resolving by the recorded version (O(1), exact) is a valid and strictly tighter
implementation of 12.4's "every version still in use" — the page names the version,
so there is nothing to guess.

## Consequences

- **An enclave blob written before a key rotation still verifies and reads** after it
  (in-session and across reopen, since the version is on the page and the keys are in
  the record/`kver[]`). Fixes a real post-rotation data-loss path.
- No format or ABI change to `cdb_blob_ref` (no version field added); `cdb_blob_writer`
  gains an internal field only (not a mirrored public config struct). No heap.
- One extra header peek of the first page per enclave-blob read (cheap; header only).
- Public (non-enclave) blobs are byte-for-byte unchanged.

## Deferred (still open under S3)

- **S3b — compaction re-encryption:** the maintenance/scrub walk (spec 3.5) that
  re-encrypts old-version pages and re-makes old-version hashes/tags under the current
  version. The engine has no scrub-budget walk yet; and with no production model
  writing enclave data pages there is little to compact. Lands with the enclave data
  path / scrub infrastructure.
- **S3c — version retirement:** drop a version from field 17 / `kver[]` once nothing
  uses it (needs S3b + usage tracking).
- **Index tags, joined-store tags & sealed references** multi-version lookup: deferred
  with the joined-store milestone (no consumer today).

## Gates / evidence

- `test_db_blob_enclave_rotation` (red→green, empirically verified): write a blob,
  rotate the enclave key, read it back with verification. Reverting the versioned-
  subkey resolution makes the read fail HMAC verification (`CDB_E_CORRUPT`, -13).
- Full `core-cpu-debug` suite green (ASan+UBSan). No new write sequence (the blob
  write path is unchanged but for a header field), so no new crash sweep; rotation's
  durability is covered by `test_enclave_rotate_crash_sweep` (ADR-0023).
