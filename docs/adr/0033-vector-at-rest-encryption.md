# 0033 — Vector collection at-rest encryption in an enclave (M27 CR5d)

- **Status:** Proposed (human review)
- **Date:** 2026-12-23
- **Spec:** 6.4 / 7.x (vector store), 12.8 (enclave confidentiality), 4.4 (per-store domain stamp).
- **Builds on:** [0025](0025-enclave-document-store-at-rest.md) (CR5a) / [0030](0030-relational-table-at-rest-encryption.md) (CR5b) — the per-store domain-stamp pattern.
- **Milestone:** M27 **CR5d** — the vector slice of #72, after document (CR5a), relational (CR5b) and graph/link (CR5c, [0032](0032-link-enclave-opaque-ref-enforcement.md)).

## Context

CR5 encrypts a store's own storage at rest, per data model, under its enclave
domain key. The vector collection has two kinds of persistent state, both sensitive:

1. **Block pages** (`CDB_PAGE_TYPE_VECTOR`) — the vectors themselves, written
   directly through `cdb_pager_write` in `block_write` (the single page-write site).
2. **Seven `cdb_index` members** — `entries` (entry → block/slot), `blocks`
   (block → occupancy), `sources` (source store/entry → entry: the provenance link
   back to the embedded document), and, when the neighbour graph is enabled, `graph`,
   `reverse`, `pending`, plus the `changes` log.

Unlike the relational table (CR5b), whose row bodies ride the already-encrypting
document layer, the vector's **block pages are raw** — so a vector collection in an
enclave previously wrote the embeddings and their provenance in the clear. Both the
vectors (which can be inverted toward the source content) and the `sources` refs
(which tie an embedding to a specific document/entry) are confidential.

The sealing mechanism already exists and is used by every `cdb_index` and the
document pool: before a page write, stamp the page header with the domain's
`key_version` via `cdb_db_domain_stamp`, and the pager encrypts it; the read callback
decrypts by the page's own recorded version. `cdb_index_set_domain` caches the domain
on an index so its node/overflow writes are stamped. Nothing wired either into the
vector store.

## Decision

Carry the enclave domain on the collection and apply the existing stamp/bind
mechanism to both kinds of page.

- New white-box field `cdb_vec_coll.domain_id` (0 = public). Set in `coll_get` from
  the store record's `info.domain_id` on open, and from `enclave_id` on create.
- New `coll_bind_domain(db, c)`: `cdb_index_set_domain` on every index the collection
  owns (guarded by `graph_on` / `changes_on`, so it is safe before the graph indexes
  exist). Called on open (after the indexes are opened), on create (after they are
  created), and the three graph indexes are bound in `vec_create_graph_in` after they
  are created and before the backfill puts.
- `block_write` stamps the block page header with `cdb_db_domain_stamp(db,
  c->domain_id, &t)` before `cdb_pager_write` when the collection is domained — sealing
  the vectors themselves. The call self-guards on domain 0, and stamping with the
  cached enclave `domain_id` resolves in memory (no catalog I/O on the write path —
  the Speed tenet).
- New public `cdb_vec_create_in_enclave(db, name, len, cfg, enclave_id, id)`: fails
  `CDB_E_INVALID_ARG` if `enclave_id` is 0, `CDB_E_SECURITY` if the enclave is not open
  (its key must be in memory to seal the pages). The record is written domained via
  `cdb_catalog_create_store_ex_domained` (CR5b). `cdb_vec_create` stays public,
  passing domain 0.

## Consequences

- **Security:** an enclave vector collection encrypts its embeddings and all of its
  indexes at rest, including the `sources` provenance refs and the neighbour-graph
  topology. Fail-closed: a search without the enclave key reads an encrypted block and
  returns `CDB_E_SECURITY`/`CDB_E_CORRUPT`; `create_in_enclave` refuses a closed/zero
  enclave.
- **Efficiency / Speed:** `domain_id` is cached on the collection at open, so neither
  `block_write` nor index binding does catalog I/O per write. One in-memory stamp per
  block write. No new on-disk structure.
- **No format / ABI / `binding.py` change** beyond the new public function and the
  reuse of the CR5b domained-catalog variant. The page encoding is unchanged (the
  domain/key_version were already header fields from S1).
- **New write sequence** (the encrypted vector insert): covered by a crash sweep —
  74 crash points × 6 fault modes (incl. REORDER), whole-or-absent after recovery.
- **Breaking semantic (intended, pre-1.0):** a vector collection in an enclave must be
  created with `cdb_vec_create_in_enclave`; the generic `create_store_in_enclave` stays
  document-only (a config-less create cannot build a vector collection).

## Gate

`test_vec_enclave`: the create gate (0 → `INVALID_ARG`, unopened enclave →
`SECURITY`); at-rest confidentiality with **two** red→green markers — neutering
`block_write`'s stamp leaks the 16-byte vector bytes into the archive, neutering
`coll_bind_domain` leaks the source-reference id — plus a fail-closed search without
the key and a successful search with the enclave open; and the insert crash sweep.
Full suite green on `core-cpu-debug` (ASan+UBSan).

## Alternatives considered

- **Route vectors through the document layer** (as CR5b does for table rows): rejected
  — the vector block format is bespoke (packed fixed-width elements, per-slot norms);
  wrapping it in documents would bloat storage and lose the vectorized scan.
- **Resolve the domain per write from the store id** (`cdb_db_store_domain`): correct
  but adds a catalog lookup per block write; caching `domain_id` on the collection
  (the `cdb_index` pattern) avoids it.

## Deferred

- A dedicated graph-enabled enclave at-rest test. The graph-index binding uses the
  same `cdb_index_set_domain` proven load-bearing by the `coll_bind_domain` red→green;
  a focused test that enables the neighbour graph on an enclave collection is a small
  follow-up.
- CR5 remaining model: **time-series**. CR2 (SEAL/REPL subkey consumption) is gated on
  CRDT #58. The deferred link option B (topology-hiding). These close out #72.
