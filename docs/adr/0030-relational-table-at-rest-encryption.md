# 0030 — Relational table at-rest encryption in an enclave (M27 CR5b)

- **Status:** Proposed (human review)
- **Date:** 2026-12-23
- **Spec:** 1.4 / 4.4 / 12.8 (enclave at-rest page encryption), 9 (relational model).
- **Builds on:** [0025](0025-enclave-document-store-at-rest.md) (CR5a — the document layer's domain stamping, which a table's row bodies reuse), [0021](0021-enclave-directory-and-catalog.md) (the store record's `domain_id`).
- **Milestone:** M27 **CR5b** — the second per-model slice of #72 (CR5 at-rest page encryption), after CR5a (document).

## Context

CR5 wires enclave at-rest encryption through each data model's page-write path by
stamping the store's `domain_id` onto every page header, so `cdb_pager_write` seals
it under the enclave key. CR5a did the document model. Before this slice a relational
table created in an enclave would write its pages **in the clear** — the #72 gap for
the relational model.

A relational table's storage is in two layers, and one was already covered:

- **Row bodies** go through the **document layer** (`cdb_doc`, keyed by the table's
  store id). CR5a's doc pool already binds its domain from the store record's
  `domain_id` **for the relational model too** (`cdb_doc.c`: the pool opens for
  `CDB_MODEL_DOCUMENT` *and* `CDB_MODEL_RELATIONAL`, binds `head`/`revs`/`fts`, and
  takes enclave data pages instead of the shared plaintext nibblet). So row bodies
  already encrypt once the store record carries a domain.
- **The table's own indexes** — the row-group index (`t->groups`), the pending-change
  index (`t->pending`), and every secondary/primary-key index (`t->idx[]`) — are
  `cdb_index` instances. `cdb_index` already stamps its node **and** overflow pages
  via `cdb_index_set_domain` (CR5a). But `cdb_table.c` never bound those domains, so
  the table's keys and row-group chunks were written unencrypted.

## Decision

Carry the table's enclave domain on the in-memory `table` handle and bind it onto
every index the table owns; create the store record domained; add a dedicated
public create entry.

- **`table.domain_id`** (new field): 0 for a public table, else the enclave domain.
  Set on load (`table_get`, from the store record's `info.domain_id`) and on create
  (threaded through `table_create_in` → `table_create_staged`).
- **`table_bind_domain`**: binds `cdb_index_set_domain` on `groups`, `pending` and
  every `idx[]` to `t->domain_id` (a no-op for a public table). Called in `table_get`
  after the indexes are opened — so every load re-binds — and at create right after
  each index is made (groups/pending in `table_create_staged`; secondary/pk indexes
  in `add_index`, before any backfill `put`, so the first write is already sealed).
- **Create record**: `table_create_staged` writes the store record via the new
  `cdb_catalog_create_store_ex_domained` (settings + domain in one record) when
  `domain_id != 0`, else the existing `create_store_ex`. A later settings update
  (`cdb_catalog_set_vector`, on schema/index change) read-modify-writes the record,
  so `domain_id` is preserved.
- **Public API**: `cdb_table_create_in_enclave(db, name, len, def, enclave_id, store)`
  — identical to `cdb_table_create` but records the enclave domain; fails closed if
  the enclave is not open (`CDB_E_SECURITY`) or `enclave_id` is 0 (`CDB_E_INVALID_ARG`),
  via the new predicate `cdb_db_enclave_is_open`. A `def`-less generic create cannot
  build a table, so the generic `cdb_db_create_store_in_enclave` stays document-only.
- The runtime index-add path (`cdb_table_create_index` → `add_index`) reads
  `t->domain_id` from the loaded handle, so an index added later to an enclave table
  is sealed too.

## Consequences

- **Security:** a relational table in an enclave is fully encrypted at rest — row
  bodies (doc layer), primary-key / secondary indexes, pending changes, and row-group
  chunks (stored through the groups index). Create fails closed when the enclave key
  is absent. Catalog **metadata** (store name, column names, schema) remains in the
  shared plaintext catalog, as for CR5a — row *content* is the confidential surface.
- **Efficiency / Speed:** the domain is cached on the table handle (no catalog I/O on
  the write path); binding is an in-memory pointer set. No new page types or commits.
- **No format / ABI / `binding.py` change** beyond the new public function and catalog
  create variant; the store record already carried `domain_id` (CR5a). `table.domain_id`
  is an internal white-box field.
- **Gates:** `test_table_enclave_at_rest` (insert a row whose primary key is a marker;
  the marker is **absent** from the archive at rest, and a pk lookup without the
  enclave fails closed — **red→green**: neutering `table_bind_domain` leaves the pk
  index plaintext, so the marker appears and the read succeeds), `test_table_enclave_create_gate`
  (fail-closed create), `test_table_enclave_insert_crash_sweep` (the encrypted insert
  is a new write sequence: 77 crash points × 6 fault runs incl REORDER, recovered with
  the enclave closed then opened, row whole-or-absent). Full suite green on
  `core-cpu-debug` (ASan+UBSan).

## Deferred

- CR5 remaining per-model slices: **graph/link**, **vector**, **time-series** stores
  in an enclave (same pattern — thread `domain_id` through each model's page-write
  path). CR2 (SEAL/REPL subkeys) is derived but consumed only by the CRDT replication
  path (#58). These close out #72.
