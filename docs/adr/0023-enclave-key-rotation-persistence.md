# 0023 — Enclave-key rotation persistence + multi-version page decryption (M27 S1)

- **Status:** Proposed (human review)
- **Date:** 2026-12-17
- **Spec:** 12.4 (key rotation), 14.3.4 (directory record fields 17/18), 14.2.5/14.2.8 (page key version/salt)
- **Supersedes/extends:** [0022](0022-kek-envelope-enclave-key-wrapping.md) (KEK envelope, G4). Builds on [0019](0019-aes-key-wrap-for-enclave-keys.md), [0021](0021-enclave-directory-and-catalog.md).
- **Milestone:** M27 gap S1 (enclave-key rotation persistence).

## Context

Before this slice `cdb_db_rotate_enclave_key` was **in-memory only**: it derived a new
enclave key, bumped the live `key_version`, re-derived the slot's subkeys, and wiped the
domain page cache. Nothing reached disk. Two defects followed:

1. **Not durable.** A reopen lost the rotation entirely — the directory record still named
   version 1, so the engine re-derived the old key.
2. **Old pages became unreadable after a rotation, even in-session.** The page key is derived
   from the enclave key plus the page's salt (spec 12.4). The read-side key callback
   (`cdb_db_domain_key_cb`) **ignored the per-page `key_version`** and always used the current
   slot key, so a page written under version 1 could not decrypt once the slot held version 2.
   The pre-existing `test_enclave_key_rotation` masked this: it only read the *new* page.

Separately, the on-disk format already carried a per-page `key_version` field (spec 14.2.5)
and the journal record a `key_version` (set on write from the enclave's current version), but
**no write path stamped the real version into the page header** — every encrypted page was
written with `key_version = 0`, and the read callback's ignoring of the field hid it. Per-page
key versioning was, in effect, specified but un-wired.

## Decision

Make enclave-key rotation **durable and multi-version-correct**, scoped to **page
decryption** (keyed content-hash / index-tag re-lookup and background re-encryption/compaction
are deferred to S3, spec 12.4).

### 1. Persist each key version in the directory record (field 17/18)

`cdb_enclave_info` gains a bounded version table — `cdb_enclave_key_version versions[CDB_ENCLAVE_KEY_VERSIONS_MAX]`
(`MAX = 8`), each `{version, key_ref, KEK-wrapped key blob}` — mirroring the single
current-version fields for the version equal to field 18 (`cur_version`). Encode writes every
version object (field 17 array, increasing order); decode reads them all and rejects
out-of-order/duplicate versions or more than `MAX`. A new catalog call
`cdb_catalog_add_enclave_key_version(cat, id, new_version, key_ref, len, wrapped)` reads the
record, appends the version, bumps field 18, and rewrites+commits the record in place
(`CDB_E_OVERFLOW` at the bound or if the record would exceed a catalog page — fail-closed,
nothing persisted).

### 2. Rotation is durable-first, then an infallible in-memory swap

`db_rotate_enclave_key_in`:
1. Bounds the in-memory version table up front (`CDB_E_OUT_OF_BUDGET` at `MAX`).
2. Resolves/derives the new key.
3. **Catalog-backed enclave** (`cdb_db_create_enclave`): KEK-wraps the new key (ADR-0022) and
   **persists** the new version via `cdb_catalog_add_enclave_key_version` — durable — *before*
   any in-memory change. A crash before the commit leaves the old current version intact; after
   it, reopen sees the new version as current and still holds every older one.
4. **Raw attached domain** (`cdb_db_enclave_attach`, no directory record): in-memory only, by
   design (raw domains are a low-level facility with no persistent record).
5. Then the in-memory swap (record the new version's raw key in the slot's `kver[]`, set it
   current, bump `key_version`) — logically infallible once durable — and wipe the domain cache.

### 3. The slot keeps every in-use version's key

The in-memory enclave slot gains `kver[MAX] = {version, enclave_key}` (plus `kver_count`),
holding every in-use version's **raw** key. Open unwraps all record versions under the KEK into
`kver[]`; create/attach seed version 1; rotation appends. `domain_page_key_for` now takes the
page's `key_version` and derives the page subkey from the **matching** version's raw key (fast
path: current version under the session salt uses the cached `page_key`). A page naming a
version the enclave does not hold fails closed (`CDB_E_SECURITY`). The read callback and the
journal-reconcile decrypt path pass the page's / record's recorded version through.

### 4. Pages record the version that encrypted them

The missing write-side wiring is added so a page carries its real version:
- `cdb_delta` gains `key_version`, threaded from the journal record in `apply_range` (and the
  doc staging-replay delta); apply hooks stamp `t.key_version = d->key_version`.
- Enclave **root** pages stamp the enclave's current version in `enclave_write_roots`.

Only root pages (engine) and the enclave test apply hooks write `domain_id > 0` pages today —
no production data model wires enclave pages yet (the CR5 per-model deferral stands), so the
surface is bounded. When a model wires enclave pages it stamps `d->key_version` the same way.

## Consequences

- **Durable rotation + no data loss across a rotation.** Old-version pages decrypt in-session
  and after a reopen; the new current key is restored from the record.
- **O(1) rotation** (one record rewrite) — no re-encryption of existing pages. Keyed
  content-hash/index-tag lookup under old versions and compaction re-encryption remain **S3**
  (spec 12.4); until then a rotation keeps all versions' keys resident (bounded at 8).
- **Bounded, fail-closed.** `MAX = 8` versions; overflow is refused (`CDB_E_OUT_OF_BUDGET` /
  `CDB_E_OVERFLOW`), never silently dropped. No heap (fixed arrays in the slot and the record).
- **Format:** additive within field 17 (more version objects) — pre-1.0, no migration.
- **Master-key rotation** is unaffected: it re-wraps only the KEK (ADR-0022), not the
  per-version blobs.

## Gates / evidence

- `test_enclave_key_rotation_persist` (red→green): writes a v1 page, rotates, writes a v2 page,
  reads the **old v1 page** after the rotation and after a **reopen**, and reads both versions'
  pages post-reopen. Before this slice the old-version read used the current key and failed
  closed, and a reopen saw only version 1.
- `test_enclave_rotate_crash_sweep`: the rotation's single-record commit swept across every
  fault mode (`DROP_UNSYNCED`, `KEEP_PREFIX`, `TORN`×3, `REORDER`) at every crash point —
  recovery is all-or-nothing (record names version 1 or 2; `version_count == cur_version`) and
  the version-1 page always decrypts.
- Full `core-cpu-debug` suite green (ASan+UBSan).
