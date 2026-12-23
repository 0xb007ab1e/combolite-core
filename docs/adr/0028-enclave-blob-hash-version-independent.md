# 0028 — Version-independent enclave blob content hash (M27 S3, prerequisite for compaction)

- **Status:** Proposed (human review)
- **Date:** 2026-12-23
- **Spec:** 12.4 / 12.2 / 14.2.5 / 14.15 (enclave key rotation, subkey derivation, content-addressed blobs).
- **Supersedes:** [0024](0024-enclave-blob-multiversion-content-hash.md) (S3a: per-version blob content hash + first-page version recovery).
- **Builds on:** [0022](0022-kek-envelope-enclave-key-wrapping.md) (the KEK envelope), [0023](0023-enclave-key-rotation-persistence.md) (per-version page keys + `kver[]`), [0021](0021-enclave-directory-and-catalog.md) (the enclave directory record).
- **Milestone:** M27 **S3** — the prerequisite that unblocks S3b compaction re-encryption + key-version retirement.

## Context

S3b is "compaction re-encryption": after a key rotation, re-encrypt pages still
written under an old key version to the current one, so the old version can be
**retired** from the bounded (`CDB_ENCLAVE_KEY_VERSIONS_MAX` = 8) version table.
Re-encrypting a page means reading it (decrypt under its old version key) and
rewriting it (seal under the current version key) — purely a page-AEAD operation.

That works for document / index / nibblet pages, but **not** for blobs as they
were designed in S3a (ADR-0024):

- An enclave blob's content hash is an **HMAC keyed by the writing version's
  content-hash subkey** (`derive_subkey(raw_key, CDB_SUBKEY_CONTENT_HASH)`), so the
  hash **changes on every key rotation**.
- That hash is the blob's content address: it is stored in **every document's blob
  reference** (`cdb_value_write_blob_ref` → `cdb_blob_ref.hash`) and re-verified on
  read against the recomputed HMAC (keyed by the version recovered from the blob's
  first page, ADR-0024).

So re-encrypting a blob to the current version would change its HMAC, invalidating
the `ref.hash` embedded in every referencing document — and there is **no reverse
blob→document index** to find and rewrite them. The keyed-per-version hash
therefore **pins the writing version forever**: a version any blob references can
never be retired by re-encryption. S3b is impossible as long as blob hashes are
version-dependent.

The root cause is a design error in S3a: keying the blob **content address** by the
**rotating** page-key chain. A content address must be stable across rotation (it
is also what makes dedup work across rotations).

## Decision

Give each enclave a **stable, version-independent blob content-hash key**, and key
every blob HMAC off it instead of the per-version subkey.

1. **A stable per-enclave blob-hash key.** At enclave creation, generate a random
   32-byte key from the env CSPRNG, **wrap it under the KEK** (AES-KW, ADR-0019),
   and persist it in the directory record as new **field 23**
   (`cdb_enclave_info.wrapped_blob_hash_key`). On open it is unwrapped under the KEK
   into the in-memory slot's `hash_key`. It is used **directly** as the blob HMAC
   key (`cdb_crypto_hash_init_hmac`).
2. **Version-independent by construction.** The blob-hash key is **not** derived
   from the enclave key or any version: `enclave_set_key` no longer derives
   `hash_key` (it still derives the version-keyed `page_key` / `index_key` /
   `seal_key` / `repl_key`). A key rotation leaves `hash_key` untouched, so a blob's
   content hash — and the `ref.hash` stored in every referencing document — stays
   valid forever, and dedup works across rotations.
3. **Blob pages stay version-encrypted.** Each blob page is still AEAD-encrypted
   under the version page key and still records its `key_version` (so it decrypts
   after a rotation, and so S3b can re-encrypt the **page** to the current version).
   Only the **content hash** is now version-independent — exactly the separation S3b
   needs: a blob page can be re-stamped to the current version **without** changing
   its hash, so document refs remain valid and blobs no longer pin a version.
4. **Blob read simplifies.** The first-page version peek and the per-version subkey
   recovery (`enclave_hash_key_for_version`, ADR-0024) are **removed**; read keys the
   HMAC off the slot's stable `hash_key` regardless of which version wrote the blob.
5. **No master-rotation handling needed.** The blob-hash key is wrapped under the
   **KEK** (like the per-version enclave keys), and a master-key rotation re-wraps
   only the KEK singleton (`db_kek_rewrap`) — so the wrapped blob-hash key is
   untouched by master rotation.
6. **Raw attached domains** have no directory record and thus no stable key, so they
   keep deriving `hash_key` from the attach key directly (in-memory only, as before).

## Alternatives considered

- **Re-hash blobs during compaction + rewrite the dedup index.** Rejected: the hash
  is the content address stored in document refs, with no reverse index to rewrite
  them — it cannot work without walking and rewriting every referencing document.
- **Don't re-encrypt blob pages; retire a version only when no blob references it.**
  Fail-safe but leaves blob-pinned versions stuck until the blobs are deleted, so
  the cap can still dead-end. Rejected in favour of removing the pin at the root.
- **Derive the blob-hash key from a stable enclave root secret** rather than a fresh
  random key. Equivalent in effect; a dedicated random key keeps the derivation
  graph simple and the key purpose explicit.
- **Keep the S3a per-version scheme and defer compaction.** Rejected: it permanently
  blocks version retirement for any enclave that stores blobs.

## Consequences

- **On-disk format change (clean break, pre-1.0, no migration):** the enclave
  directory record gains required field 23 (the wrapped stable blob-hash key);
  `decode_enclave` rejects a record without it (`CDB_E_CORRUPT`). An enclave written
  under the old (S3a) scheme is not readable by the new code — acceptable now (no
  external users; test fixtures regenerate). `cdb_catalog_create_enclave` gains a
  `wrapped_blob_hash_key` parameter.
- **Net simplification:** `enclave_hash_key_for_version` and the first-page version
  recovery on blob read are gone; blob read is a single stable-key lookup.
- Blobs no longer pin a key version, so S3b compaction can re-encrypt blob **pages**
  to the current version and retire old versions — the prerequisite is met.
- No `cdb_blob_ref` / `binding.py` / ABI change beyond the catalog create signature.
- **Gates (test_enclave_store, test_catalog):** blob-survives-rotation (written under
  v1, still verifies after rotation to v2 — now via the stable key, no recovery),
  blob-survives-reopen (stable key unwrapped from the record), the create/open/rotate
  crash sweeps (field 23 rides the existing enclave-create commit, all-or-nothing),
  and the field-23 round-trip in `test_catalog`. Full suite green (core-cpu-debug,
  ASan+UBSan).

## Deferred

- **S3b compaction re-encryption + key-version retirement** (the slice this unblocks):
  the scrub-budget page walk that re-encrypts old-version pages (documents, index,
  nibblet, and now blob pages) to the current version, plus
  `cdb_catalog_retire_enclave_key_version` + the explicit `cdb_db_compact_enclave`
  API and auto-on-cap rotation.
- Index/joined-store keyed tags under old versions (no consumer yet, as in ADR-0024).
