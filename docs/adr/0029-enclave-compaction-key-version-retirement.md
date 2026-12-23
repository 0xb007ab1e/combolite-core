# 0029 — Enclave compaction: re-encrypt to current + key-version retirement (M27 S3b)

- **Status:** Proposed (human review)
- **Date:** 2026-12-23
- **Spec:** 12.4 / 14.3.4 (enclave key rotation, the bounded version table, scrub/compaction).
- **Builds on:** [0028](0028-enclave-blob-hash-version-independent.md) (S3 — the version-independent blob content hash that unblocked this), [0023](0023-enclave-key-rotation-persistence.md) (per-version page keys + `kver[]`), [0027](0027-enclave-refuse-writes-overdue.md) (G2 rotation reset), [0021](0021-enclave-directory-and-catalog.md) (the enclave directory record).
- **Milestone:** M27 **S3b** — compaction re-encryption + key-version retirement.

## Context

An enclave page is sealed with the AEAD key of the version that *wrote* it, and its
version is recorded in its (authenticated-not-encrypted) header (ADR-0023). After a
key rotation the old version's raw key is retained in the in-memory `kver[]` and its
wrapped form in the directory record, so old pages still decrypt. That table is
**bounded** (`CDB_ENCLAVE_KEY_VERSIONS_MAX` = 8): before S3b, the 8th rotation hit
the cap and returned `CDB_E_OUT_OF_BUDGET` (S1) because a version could not be
retired while live pages still depended on it, and there is no reverse page→version
index to find them cheaply on demand.

ADR-0028 removed the last obstacle (blob content hashes are now version-independent,
so a blob page can be re-encrypted without invalidating the `ref.hash` in every
referencing document). Every enclave page — document, index, nibblet, **and** blob —
is now re-encryptable purely by page-AEAD re-stamp. S3b uses that to **compact** an
enclave: move every page off its old version onto the current one, then retire the
old versions, freeing room in the bounded table.

## Decision

A compaction operation (`cdb_db_compact_enclave`) with two steps, ordered for crash
safety, plus an automatic trigger at the rotation cap.

### 1. Re-encrypt every non-current page to the current version

`db_reencrypt_to_current` walks the pager's logical id space in bounded batches
(`CDB_COMPACT_BATCH` = 64 pages per archive commit — bounds the dirty set a single
commit flushes, Efficiency, while keeping the walk resumable). For each batch:

- **Scan** (baton-free): `cdb_pager_peek` reads each page's header only (no key) and
  collects the committed pages whose `domain_id` is this enclave and whose
  `key_version` is not the current one.
- **Convert** (under the baton, `catalog_ready` → `finish_archive_op`): for each hit,
  `cdb_pager_read` decrypts it under its recorded (old) version, the header's
  `key_version` is set to the current version, and `cdb_pager_write` re-seals it. The
  logical content is unchanged — including any blob content hash, which ADR-0028 made
  version-independent, so a re-encrypted blob keeps its `ref` valid.

The scratch is a caller-owned `page_buf` (≥ one page), the blob-API idiom — no heap
in core. The commit phase tolerates a page freed, or already current, between scan
and convert (a concurrent writer only ever writes the current version).

### 2. Retire every non-current version

After **all** pages are current, each non-current version is retired — from the
directory record via the re-added `cdb_catalog_retire_enclave_key_version` (one
commit per version: decode the record, `memmove` the version out of `versions[]`,
re-encode, write; never the current version, always ≥ 1 entry left), and then from
the in-memory slot, which is shrunk to hold only the current version with the retired
versions' retained raw keys wiped (`cdb_crypto_wipe`).

A raw attached domain (no directory record) prunes its slot only.

### 3. Auto-on-cap

`db_rotate_enclave_key_in` no longer fails flat at the cap. When
`kver_count >= CDB_ENCLAVE_KEY_VERSIONS_MAX` it env-allocates one page of scratch and
runs the compaction, dropping the slot to a single version so the rotation proceeds.
With **no** allocator (pure MCU) it still returns `CDB_E_OUT_OF_BUDGET`, so the
caller compacts explicitly first with its own buffer. Both triggers ship: the
explicit public `cdb_db_compact_enclave(db, enclave_id, page_buf, page_buf_len)` and
this automatic one.

## Crash safety

Compaction is a new multi-commit write sequence, so it carries a crash sweep
(`test_enclave_compaction_crash_sweep`: 101 crash points × 6 fault runs, all modes
including REORDER). The invariant is the **re-encrypt-before-retire ordering**: every
page is moved off a version before that version is retired, so no live page is ever
left under a dropped key. Therefore at *any* crash point recovery reads every
document whole and correct (compaction re-encrypts, it never drops data), and a
re-compaction after recovery completes (idempotent, resumable — all versions stay
decryptable until their pages are gone). Each batch and each retire is one atomic
archive commit; a torn page write is discarded by recovery, never half-applied.

## Consequences

- **Efficiency:** bounded batches, caller-owned scratch (no heap in core on the
  explicit path; one env-alloc of a single page on the auto path, freed immediately).
  The version table stays bounded, so rotation is unbounded in count.
- **Speed:** compaction is an explicit maintenance operation, off the hot write path;
  the only hot-path effect is auto-on-cap, which fires at most once per 8 rotations.
- **Security:** retired versions' raw keys are wiped from memory; fail-closed on any
  error mid-walk (the op returns the error, leaving a consistent, re-compactable
  state). No rolled crypto (page AEAD + the existing KEK envelope).
- **No format / ABI / `binding.py` change** to on-disk structures: the directory
  record's `versions[]` simply shrinks (a normal record rewrite). New public API
  `cdb_db_compact_enclave`; `cdb_catalog_retire_enclave_key_version` re-added.
- **Gates:** `test_enclave_compaction` (re-encrypt + retirement across three versions,
  in-session and across reopen; red→green: neutering the re-encryption write leaves
  old pages behind while their versions retire, so old documents become undecryptable
  and the reads go red), `test_enclave_rotation_autocompacts_at_cap` (many more
  rotations than the cap all succeed), and the crash sweep above.

## Alternatives considered

- **A reverse page→version (or blob→doc) index** to re-key in place without
  re-encrypting: rejected — extra persistent structure, extra write-path cost, and
  ADR-0028 already made it unnecessary for blobs.
- **Retire lazily / per-rotation** (retire the oldest as each rotation adds one):
  rejected — it would re-encrypt one version's pages on every rotation (hot-path
  cost), versus batching the work into an occasional maintenance pass.
- **Fail at the cap forever (keep S1):** rejected — it caps an enclave's lifetime
  rotations at 8, unacceptable for a long-lived enclave.

## Deferred

- A scrub-budget / time-sliced compaction for very large enclaves (walk the whole id
  space incrementally across calls); the current walk is single-shot under the lock.
- Reclaiming the pages of a dropped enclave (G-series drop retains pages; unrelated).
