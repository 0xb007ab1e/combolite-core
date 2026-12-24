# 0032 — Links into an enclave must use opaque references (M27 CR5c, option A)

- **Status:** Proposed (human review)
- **Date:** 2026-12-23
- **Spec:** 6.1 / 6.11 (references), 12.8 (enclave confidentiality).
- **Builds on:** [0025](0025-enclave-document-store-at-rest.md) / [0030](0030-relational-table-at-rest-encryption.md) (CR5a/b: entity content is already encrypted in its own store).
- **Milestone:** M27 **CR5c** — the graph/link slice of #72, **option A** (the per-enclave encrypted link sub-store, option B, is deferred).

## Context

CR5 wires enclave at-rest encryption per data model. The document (CR5a) and
relational (CR5b) models stamp their store's `domain_id` onto every page so
`cdb_pager_write` seals it. **The link/graph model does not fit that pattern:** the
link store (`$links`) is a **global singleton** (one per DB, `cdb_link_is_store`) of
edges on two public `cdb_index`es. It is not per-enclave — edges deliberately span
every store and domain — so there is no single `domain_id` to stamp it with.

The confidentiality exposure for links is different from content: an edge key records
`{store, entry}` for both endpoints (`put_ref`, 25 bytes each). Entity *content* is
already encrypted in its own store (CR5a/b), but if an edge touching an enclave entity
is stored with a **raw** `cdb_ref_entry(enclave_store, entry)`, the public `$links`
index leaks the **relationship** — which enclave entity links to which — in the clear.

The model already provides the right tool: `cdb_ref_opaque(store_or_domain,
enclave_ptr)` (`CDB_REF_OPAQUE`), a pseudonymous token the application resolves, which
the integrity path already handles (`enclave_ref_live` checks only that the enclave is
open). But **nothing enforced its use** — `link_add_in` accepted any `cdb_ref`, so a
caller could (accidentally or otherwise) write real enclave ids into the public index.

## Decision

Make opaque references **mandatory** for enclave endpoints, fail-closed, at every
link mutation that ingests a reference.

- A new `ref_enclave_guard(db, r)`: an opaque ref passes; otherwise the endpoint's
  `store` is resolved to a domain via `cdb_db_store_domain` (CR5b) and, if it is an
  enclave (domain ≠ 0), the call is refused with **`CDB_E_SECURITY`**. A public or
  unknown store passes.
- The guard runs on **both** `source` and `target` in `link_add`, `link_reinforce`
  and `link_remove` — the complete set of ref-ingesting mutations — placed right after
  `tx_ready`/weight validation and **before** `ref_live`/`tx_state`, so a raw enclave
  ref is rejected before any index key is formed or any liveness I/O runs.
- The `$links` store **stays public**: the relationship graph is structural metadata,
  and cross-domain edges (one or both ends in different enclaves, or one public) can
  only live in one shared index. Opaque tokens pseudonymize the enclave ends; content
  stays encrypted in the owning stores.

## Consequences

- **Security:** the public link index can no longer record a real enclave store/entry
  — an enclave relationship is pseudonymized by construction, fail-closed. Complete
  mediation: every ref-ingesting mutation is guarded, not just `add`.
- **Efficiency / Speed:** one `cdb_db_store_domain` resolve per endpoint, on the link
  mutation path only (not a hot read path); `link_add` already does catalog liveness
  lookups, so the marginal cost is negligible. No new on-disk structure, no new store.
- **No format / ABI / `binding.py` change:** a pure guard; `cdb_ref_opaque` and
  `CDB_REF_OPAQUE` already existed. No new write sequence (the guard only *rejects*
  before writing), so no new crash sweep — like the G2 refuse-writes guard (ADR-0027).
- **Breaking semantic (intended):** callers that previously passed a raw enclave ref
  into a link now get `CDB_E_SECURITY` and must use `cdb_ref_opaque`. Pre-1.0, no
  migration.
- **Residual exposure (accepted for option A):** edge *existence*, *type*, and graph
  *topology* remain visible in the public index — only the real ids are hidden. The
  opaque token's unlinkability is the application's responsibility (the core stores it
  verbatim). Hiding topology needs option B.

## Gate

`test_link_enclave_requires_opaque_ref`: a raw enclave ref as the link source or
target is refused (`CDB_E_SECURITY`); the same endpoint as an opaque ref is allowed; a
public-to-public link is unaffected; `link_remove` is guarded too. **Red→green**:
neutering `ref_enclave_guard` lets the raw enclave link through (returns `CDB_OK`,
leaking the real id), failing the "must be refused" assertion. Full suite green on
`core-cpu-debug` (ASan+UBSan).

## Alternatives considered

- **Option B — per-enclave encrypted link sub-store** (edges wholly inside one enclave
  stored in a domain-stamped link index, encrypting existence + topology): the only
  option that hides graph shape, but a milestone on its own — new per-enclave store
  lifecycle, multi-store traversal, and it **still needs A** for cross-domain edges.
  **Deferred**; A composes cleanly under it later.
- **Option C — leave links public, document only:** rejected — it leaves the real-id
  leak in place and demotes a gatable rule to prose (contrary to the deterministic-gate
  mandate).

## Deferred

- Option B (per-enclave encrypted link sub-store) for topology-hiding.
- CR5 remaining models: **vector**, **time-series** (same per-store domain-stamp
  pattern as CR5a/b). CR2 (SEAL/REPL subkey consumption) is gated on CRDT #58. These
  close out #72.
