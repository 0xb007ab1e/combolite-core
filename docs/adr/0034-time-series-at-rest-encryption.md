# 0034 — Time-series store at-rest encryption in an enclave (M27 CR5e)

- **Status:** Proposed (human review)
- **Date:** 2026-12-24
- **Spec:** 6.x / 7.x (time-series store), 16.1/16.5 (nibblets), 12.8 (enclave confidentiality).
- **Builds on:** [0025](0025-enclave-document-store-at-rest.md) (CR5a — established the nibblet/enclave rule) / [0030](0030-relational-table-at-rest-encryption.md) (CR5b) / [0033](0033-vector-at-rest-encryption.md) (CR5d).
- **Milestone:** M27 **CR5e** — the time-series slice of #72, the **last** CR5 data model (document, relational, graph/link, vector done).

## Context

The time-series store has the same two-layer shape as the vector collection (CR5d):
**block pages** (`CDB_PAGE_TYPE_TS_BLOCK` — the data points, written through
`cdb_pager_write` in `blk_write`) and **four `cdb_index` members** — `keys` (series
key → series id; the series key is the metric name and tags, itself identifying),
`series` (id → record), `blocks` ((series, first ts) → block), and `held` (late points
awaiting reconciliation). All are confidential for an enclave store.

A new wrinkle surfaced here that CR5a..d did not exercise with a marker. A small
time-series block is not written as a page at all: `blk_store` packs it as a
**nibblet** (`cdb_nib_put`, spec 16.5). The nibblet store is, by the decision made in
CR5a, **a single shared, domain-0 (plaintext) structure** — `cdb_nib_put` buckets
every record onto a domain-0 page and never consults the caller's store domain (see
the comment in `cdb_doc.c`: an enclave document "MUST NOT pack its revision there --
that would leak the body at rest and cross the enclave's crash-recovery boundary").
The document layer already guards against this (`!first && cdb_nib_fits && pool->
domain_id == 0`); the time-series `blk_store` did not, so a small point in an enclave
series was written to a plaintext nibblet — the leak a first implementation missed and
the at-rest test caught.

## Decision

Apply the same per-store domain-stamp/bind mechanism as CR5d, and adopt CR5a's
nibblet rule for time-series blocks.

- New white-box `cdb_ts_store.domain_id` (0 = public), set in `ts_get` from the store
  record on open and from `enclave_id` on create.
- New `ts_bind_domain(db, t)`: `cdb_index_set_domain` on `keys`, `series`, `blocks`,
  `held`; called on open (after the indexes open) and on create (after they are
  created). A no-op for a public store.
- `blk_write` stamps the block page header via `cdb_db_domain_stamp(db, t->domain_id,
  &h)` before `cdb_pager_write` when the store is domained (self-guards on 0; cached
  domain, no catalog I/O on the write path — the Speed tenet).
- **`blk_store` skips the nibblet for an enclave store** (`cdb_nib_fits(db, len) &&
  t->domain_id == 0`), so an enclave block always takes a domain-stamped page via
  `blk_write` — mirroring `cdb_doc.c`. Public series keep the nibblet fast path.
- New public `cdb_ts_create_in_enclave(db, name, len, late_mode, lateness, enclave_id,
  store)`: `CDB_E_INVALID_ARG` if `enclave_id` is 0, `CDB_E_SECURITY` if the enclave is
  not open; the record is written domained via `cdb_catalog_create_store_ex_domained`
  (CR5b). `cdb_ts_create` stays public, passing domain 0.

## Consequences

- **Security:** an enclave time-series store encrypts its points and all of its
  indexes at rest, including the series keys (metric names/tags). Fail-closed: a range
  read without the enclave key reads an encrypted block and returns
  `CDB_E_SECURITY`/`CDB_E_CORRUPT`; `create_in_enclave` refuses a closed/zero enclave.
- **Efficiency / Speed:** `domain_id` is cached on the store at open; neither
  `blk_write` nor index binding does catalog I/O per write. Enclave series trade the
  nibblet packing for a page per small block — a deliberate confidentiality-over-
  density choice, matching the document layer; public series are unchanged.
- **No format / ABI / `binding.py` change** beyond the new function and the CR5b
  domained-catalog variant; page encoding unchanged (domain/key_version are header
  fields since S1).
- **New write sequence** (the encrypted append, now page-based for enclave series) →
  covered by a crash sweep (76 crash points × 6 fault modes incl. REORDER, whole-or-
  absent after recovery).
- **Breaking (pre-1.0):** an enclave time-series store must be created with
  `cdb_ts_create_in_enclave`.

## Gate

`test_ts_enclave`: the create gate (0 → `INVALID_ARG`, unopened enclave →
`SECURITY`); at-rest confidentiality with **three** red→green checks — neutering the
nibblet-skip sends the point to a plaintext nibblet, neutering `blk_write`'s stamp
leaves the block page unencrypted (both leak the point bytes), and neutering
`ts_bind_domain` leaks the series key; plus a fail-closed range read without the key, a
successful read with the enclave open, and the append crash sweep. Full suite green on
`core-cpu-debug` (ASan+UBSan).

## Note — nibblets and the earlier CR5 slices

The nibblet-is-shared-domain-0 rule is pre-existing (CR5a). The document layer already
avoids it. This slice confirms the time-series block path now does too. The relational
column-chunk path (`cdb_rowgroup.c`) and the overflow-tail path (`cdb_overflow.c`) also
use `cdb_nib_put`; whether an enclave table's small column chunks or overflow tails can
reach the nibblet (they may already be forced to pages by their own layers) is worth a
confirming at-rest test — tracked as a follow-up, not a known leak.

## Deferred

- A confirming at-rest test for enclave relational column-chunk and overflow-tail
  nibblet avoidance (the note above).
- CR2 (SEAL/REPL subkey consumption, gated on CRDT #58); the deferred link option B.
  With CR5e, **CR5 at-rest is complete for every data model** — this is the last model
  of #72's CR5.
