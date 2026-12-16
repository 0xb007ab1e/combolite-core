# 19. Deterministic AES Key Wrap (RFC 3394) for enclave/domain key wrapping

Date: 2026-12-15

## Status

Proposed (human review)

M27 prerequisite. The master key wraps every enclave/domain key, and M27 is the
milestone that first **persists** wrapped keys on disk, so the wrap primitive is
settled here before any wrapped key becomes a durable, format-bearing artifact.

## Context

Envelope key wrapping (spec 12.2/12.4) protects each enclave or joined-store key
by wrapping it under the database master key; the archive stores only key
*references*, and the keystore holds the wrapped key.

The wrap primitive has moved twice:

1. **Fixed-nonce AES-256-GCM (bug, GHSA-2xx7-85rc-w3q8, CWE-323).** Every key was
   wrapped under the master key with the *same* AES-GCM nonce. Two wrapped keys
   under one master key then shared a `(key, nonce)` pair — the keystreams cancel
   (`ct_a ^ ct_b == key_a ^ key_b`) and GCM's authentication key is recoverable,
   so wrapped keys could be forged. No exposure on disk (nothing persisted a
   wrapped key yet).
2. **Per-wrap random nonce (interim fix, `fix_crypto-wrap-nonce`).** Each wrap drew
   a fresh 96-bit random nonce stored alongside the ciphertext
   (`CDB_WRAPPED_KEY_SIZE` = nonce ∥ tag ∥ ciphertext = 60 bytes). Correct, but its
   safety *relies on the RNG never repeating a nonce* across all wraps under one
   master key over the key's lifetime (rotation re-wraps every open enclave). That
   is a birthday bound on a security-critical, long-lived boundary.

Because M27 is about to persist wrapped keys as a durable format, this is the
moment to remove the residual nonce-randomness dependency rather than bake it into
the on-disk keystore and migrate later.

## Decision

Wrap enclave/domain keys with **deterministic AES Key Wrap** — NIST SP 800-38F
mode **"KW"**, **RFC 3394** — via mbedTLS **`nist_kw`** (an approved, already-vendored
dependency; no new `third-party/` entry, no hand-rolled crypto, per the project
tenets and ADR-0010).

- The 32-byte key is a whole number of 64-bit semiblocks, so plain **KW** applies
  (no KWP / RFC 5649 padding).
- **`CDB_WRAPPED_KEY_SIZE` = 40** = `CDB_CRYPTO_KEY_SIZE` (32) + `CDB_KW_ICV_SIZE`
  (8): wrapped material ∥ 8-byte integrity check value. No nonce, no separate tag.
- The wrap is **deterministic and nonce-free**: there is no `(key, nonce)` pair, so
  the CWE-323 reuse class is **structurally impossible**, and no RNG is consulted.
- Unwrap verifies the ICV and **fails closed** (`CDB_E_CORRUPT`, mapped to
  `CDB_E_SECURITY` at the keystore read path) on any mismatch, emitting **no** key
  bytes.
- **`cdb_crypto_wrap_key_env` is removed.** It existed only to route the random
  nonce through the environment RNG hook; KW needs no RNG. Callers use the single
  `cdb_crypto_wrap_key`.

### Why this is safe to change now

No wrapped key is persisted before M27 (the only prior caller,
`cdb_db_rotate_master_key`, wraps transiently to verify a round-trip and wipes the
result). Changing `CDB_WRAPPED_KEY_SIZE` 60 → 40 therefore breaks no on-disk
format.

### Alternatives considered

- **Keep the random-nonce GCM wrap.** Correct, but keeps a nonce-uniqueness
  dependency on the security-critical keystore boundary and bakes a 60-byte
  nonce-bearing blob into the M27 format. Rejected: the point of acting before M27
  is to not persist that dependency.
- **AES-KWP / RFC 5649.** Handles non-8-aligned key lengths; unnecessary here (32
  bytes is block-aligned) and larger. Rejected as not needed.

## Consequences

- **Tenets.** Security: removes reliance on nonce randomness at the keystore
  boundary; fail-closed unwrap (ICV). Efficiency: smaller wrapped blob (40 vs 60),
  one fewer RNG draw per wrap, `nist_kw` already compiled (no new dependency).
  Speed: wrap/unwrap is a handful of AES blocks, off any hot path.
- **Testability improves.** A deterministic wrap has a **known answer**: the wrap is
  held to the **RFC 3394 §4.6** KAT (256-bit KEK, 256-bit key → exact 40-byte
  output) plus a determinism test (identical inputs → identical wrap) and the
  existing tamper/wrong-key fail-closed tests. The former per-wrap-nonce-uniqueness
  regression is retired — the property it guarded no longer exists.
- **Red→green.** Both new tests were proven to **fail** against the pre-change wrap
  (random-nonce output ≠ RFC vector; non-deterministic output), green after.
- **Spec/docs.** Spec 12.2 names the wrap primitive; CHANGELOG, FAQ, README
  Known-Issues/ToDos and BACKLOG updated in the same change (docs currency).
- **API.** `cdb_crypto_wrap_key_env` removed; `CDB_WRAPPED_KEY_SIZE` and
  `CDB_KW_ICV_SIZE` are the new size constants. Pre-1.0, no external consumer
  depends on the old symbol.
