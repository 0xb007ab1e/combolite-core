# 21. Enclave directory records and per-enclave catalog (M27)

Date: 2026-12-16

## Status

Proposed (human review)

Implements spec 12.8, 14.3.4 and 14.3.5. Builds on ADR-0019 (deterministic AES
Key Wrap — the key-wrap primitive), ADR-0007 (pager page-format evolution),
ADR-0004 (reconciled write-set ring / single-commit atomicity) and ADR-0013
(coordinator clock).

## Context

Before M27 an "enclave" (encryption domain, spec 12.1/12.8) existed only in
memory: a caller activated a domain by ID + key reference, the pager derived the
domain's page subkey, and nothing durable recorded that the domain existed. There
was no directory of enclaves, no per-enclave catalog, and open trusted a
caller-supplied ID and key with no cross-check.

M27 makes an enclave a **persistent, first-class catalog object**: it must be
discoverable (a directory record in the public catalog), carry its own encrypted
catalog (root pages), be opened from that record (not from caller trust), and
hold a rotation policy. The milestone's spec sections are structural; this ADR
records the architecture those sections drove.

## Decision

An enclave is a catalog object with a public directory record and two private
root pages, created, opened and governed as follows.

### 1. Shared object-ID counter; the engine assigns the ID

Enclave IDs are drawn from the **same monotonic object-ID counter as stores**
(spec 14.3.2, 4.12), so an ID is unique across the whole database, never reused,
and survives a move. `cdb_db_create_enclave` **assigns** the ID (peeks the
counter, advances it on commit) and returns it; the caller no longer chooses it.
This closes the store/enclave ID-collision class by construction.

### 2. Kind-3 directory record in the public catalog body

The record lives in the public catalog's mirrored B+tree under key `01`+ID only
(no name key `02`: enclaves are addressed by ID, not name). Fields: `1` kind=3,
`2` ID, `10` creating commit, `11` flags (bit 0 = dropped), `17` key versions
(`{version, key reference}` array), `18` current version, `19` root pages
`[primary, mirror]`, `20` rotation `{last, interval, overdue}`, `21` held-log
head. Encoding is the canonical shared value encoding (14.6); the decoder
validates and rejects anything else.

### 3. Two enclave root pages (type `0x000A`), one atomic create

Field 19 names a **primary and a mirror** root page, each a 128-byte payload
(magic `\x89CDBENC\n`, format version, domain ID, commit sequence, seven catalog
roots), **encrypted under the enclave's page subkey** and written alike (3.5).
Create opens the domain in memory first (so the pager encrypts the pages), writes
both pages, then writes the directory record naming them — **all in one archive
commit** (ADR-0004), with the in-memory slot cleared on failure. At M27 the seven
catalog roots are 0 (an enclave's own catalog is empty until it holds objects).
The new multi-page write sequence is held to a dedicated crash sweep
(all-or-nothing recovery across every fault mode, REORDER included).

### 4. Open from the record; authenticate; fail closed

`cdb_db_open_enclave(db, enclave_id)` takes **only the ID**. It reads the record,
resolves the record's **stored** current-version key reference (never a
caller-supplied one), opens the domain, and **authenticates** the derived key by
reading a root page (primary, then mirror). A key that authenticates neither page
is the wrong key: the open fails `CDB_E_SECURITY` and **caches nothing** (14.3.5).
A non-enclave or dropped ID is `CDB_E_NOT_FOUND`.

### 5. Two open paths, by trust level

- `cdb_db_open_enclave(db, id)` — **catalog-backed**: the record is the source of
  truth (the public API and the CMBQL `OPEN ENCLAVE` path).
- `cdb_db_enclave_attach(db, domain_id, key_ref)` — **raw**, catalog-free: resolve
  a caller reference and open a domain with no directory record and no page
  allocation, for the pager/salt layer and internal callers that address
  encryption domains directly, below the enclave catalog (12.1, 14.2.8).

### 6. Per-enclave rotation policy; refuse-open enforced

Create persists an interval (ns; 0 = the database configuration's default) and an
overdue response (0 default / 1 warn / 2 refuse-writes / 3 refuse-open) in the
record. Open computes expiry **from the record's own timer** —
`now - rotate_last > interval` — defaulting the interval to the db config
(`rotation_interval_days`, days→ns, overflow-guarded) and the response to the db
rotation policy, and **refuses to open** (`CDB_E_SECURITY`, before any key is
fetched) an overdue enclave whose response is 3. `now` is the coordinator's
monotonic-backed clock (ADR-0013), so a backward wall-clock jump cannot flap the
decision. The injectable clock makes expiry deterministically testable.

### 7. CMBQL grammar matches the one-operand API

The strict compiler takes one operand per enclave statement — `CREATE ENCLAVE KEY
<key>` / `create_enclave(<key>)` (ID assigned), `OPEN ENCLAVE <id>` /
`open_enclave(<id>)` (key from the record) — and rejects the old two-operand
forms (`test_compile_reject` is the boundary gate). `ROTATE ENCLAVE <id> KEY
<uri>` is unchanged (rotation names its new key).

## Alternatives considered

- **Caller-chosen enclave IDs.** Simpler API, but collides with store IDs and
  breaks on a move. Rejected: a shared counter is the spec model and is
  collision-free by construction.
- **Caller supplies the key reference on open.** Keeps the pre-M27 signature, but
  the record already holds the authoritative reference; trusting a caller value
  contradicts "the record is the source of truth" and re-introduces a mismatch
  surface. Rejected for the catalog path; retained only on the raw `attach` path.
- **Caller-set rotation-expired flag (as the master-key path does).** The master
  path's app owns the master timer and sets `rotation_expired` directly. An
  enclave's record **owns its own timer** (`rotate_last` + `interval`), so
  computing expiry from it is more correct, self-contained, and works across
  processes/reopens without an API to poke per enclave. Chosen over mirroring the
  master flag.

## Consequences

- **Tenets.** *Security:* open authenticates and fails closed (wrong key →
  SECURITY, nothing cached); create is crash-swept all-or-nothing; rotation
  refuse-open is enforced before any key is fetched; canonical encoding rejected
  on decode. *Efficiency:* no-heap (128-byte root on the stack, caller buffers,
  fixed enclave-slot array → `OVERFLOW`). *Speed:* open is one B-tree lookup + a
  key derive + one or two page reads, once per session, off any hot path.
- **Breaking API (pre-1.0, no external consumer).** `cdb_db_create_enclave` →
  `(db, key_ref, rotate_interval, rotate_overdue, out_id)`; `cdb_db_open_enclave`
  → `(db, enclave_id)`. The `CREATE_ENCLAVE`/`OPEN_ENCLAVE` muts are 1-arg and the
  CMBQL grammar drops the vestigial operands. Callers that opened a raw
  attach-domain by a second handle moved to `cdb_db_enclave_attach`.
- **Catalog layer.** `cdb_catalog_create_enclave` / `cdb_catalog_get_enclave`
  (kind-3 encode/decode) and `cdb_db_enclave_root_read` (primary→mirror fall-back,
  magic/version/domain validation) are the new surface.
- **Relationship to ADR-0019 (key wrap).** M27 persists the directory record, the
  key **reference** and the encrypted root pages. Resolving-and-unwrapping the
  reference **under the master key** against the external keystore (ADR-0019's KW
  primitive) is **not yet wired** — open currently resolves a bare provider URI.
  That wiring is the remaining G4 slice, blocked on the AES-KW change (#130)
  landing in `main`. ADR-0019's "M27 first persists wrapped keys" is thus staged:
  M27 lands the format that will carry them; G4 lands the wrapped key on disk.
- **Deferred, tracked (BACKLOG).** G2 refuse-writes (no enclave data-store write
  path exists at M27, so the guard would be unprovable — deferred to the
  enclave-store slice); G4 wrapped keys (above); G6 dropped-open test (no drop API
  yet); G7 directory-record mirror fall-back test (low; shared `read_record`
  path). Joined stores (kind 4) and the held log (field 21) are reserved for later
  milestones.
- **Docs currency.** Spec 12.8/14.3.4/14.3.5, CHANGELOG, BACKLOG, milestones and
  this ADR updated in the same work.
