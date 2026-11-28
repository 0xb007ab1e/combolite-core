# Requirements Spec — Audit #72 CR5 Activation, Slice 1/2: Enclave Store Membership (Option A)

## 1. Problem & Business Outcome
**Problem.** At-rest page encryption machinery (AEAD seal/open, enclave lifecycle, catalog `domain_id` field, central record tagging) is fully built and correct, but **inert**: nothing ever *sets* `cdb_store_info.domain_id`, so `store_domain()` always returns 0 and **every page is written plaintext**. The feature is shipped-but-dark.

**Outcome.** Deliver the single missing link — a public API to assign a store to an open enclave and persist that membership — so a joined store's pages become AEAD-encrypted. Measurable success: **a store joined to an open enclave writes pages whose on-disk body ≠ plaintext and round-trips; a non-joined store is byte-for-byte identical to pre-change `main`.** Proven red→green (plaintext on `main`, ciphertext after slice) with full ctest green under `core-cpu-debug` (ASan+UBSan).

## 2. Scope & Non-Goals
**In scope (Slice 1, Option A):**
- New catalog mutator `cdb_catalog_set_domain` (set `domain_id`, stage+commit, mirroring `cdb_catalog_set_vector`).
- New public API `cdb_db_store_set_enclave` (assign store→open enclave, persist via mutator, full fail-closed contract).
- Deterministic tests proving encrypt-on-join, persistence across reopen, tamper fail-closed, inert unchanged, every fail-closed status.

**Non-goals (explicitly out):**
- Option B self-enclave sugar (`set_encrypted`/`open_encrypted`) — Slice 2.
- Per-model page-write edits — central `store_domain` tagging already covers all models.
- Non-empty-store re-encryption / retroactive join — **deferred** (fails closed `CDB_E_STATE`).
- Any new crypto; any change to ring / #33 / #42 logic or unrelated models.
- Any change to the `domain_id==0` inert path.

**Guard:** if any call site needs more than described, STOP and report rather than expand scope.

## 3. Stakeholders & Users
- **Users:** application developers embedding CDB who want per-store at-rest encryption, holding keys app-side via a `key_provider`.
- **Sign-off:** repo owner (johnannis@fablabfortsmith.org); SSDLC security gate (ASan+UBSan + ctest under `core-cpu-debug`); the behavioral spec-gate (requirement→site→test).

## 4. Functional Requirements
- **FR1** — A catalog mutator persists a store's encryption `domain_id` using the existing stage-and-commit pattern; unknown/dropped store fails closed.
- **FR2** — A public API assigns a store to an **open** enclave, persisting its `domain_id`, under the db lock, honoring the full fail-closed contract (invalid arg / not-open / not-found / non-empty / RBAC).
- **FR3** — After a successful join, a **new** page write for that store is AEAD-encrypted (via existing seal hook; `store_domain` path (a) now returns the enclave id).
- **FR4** — Membership persists: after join + close + db reopen + enclave re-open (key_ref), the store's records decrypt and read back.
- **FR5** — Non-joined stores (`domain_id==0`) are unchanged — inert legacy path, byte-for-byte identical to `main`.
- **FR6** — Keys stay app-side (never persisted in the DB, never logged); transient key material zeroized; every auth failure fails closed.
- **FR7** — File integrity: every edited translation unit emitted **whole** (no elision/fragment/diff-as-source); all prior declarations remain defined; each compiles whole; no stray files.

## 5. Acceptance Criteria

AC1: `cdb_catalog_set_domain(cat, store_id, domain_id)` sets the store's `domain_id` and stage+commits the catalog record (same stage-and-commit flow as `cdb_catalog_set_vector`); an unknown/dropped store returns `CDB_E_NOTFOUND`.
    sites: cdb_catalog_set_domain
    tests: tests/test_enclave_membership_72.c::test_set_domain_persists_and_notfound

AC2: `cdb_db_store_set_enclave(db, store_id, enclave_id)` on an open enclave + empty store returns `CDB_OK` and persists `domain_id = enclave_id`.
    sites: cdb_db_store_set_enclave
    tests: tests/test_enclave_membership_72.c::test_set_enclave_ok_on_empty

AC3: After a successful join, writing a record causes the store's on-disk page body to be AEAD-encrypted (raw bytes ≠ plaintext) and to round-trip (read back == original). Red→green: on `main` (no `set_enclave`) the page is plaintext; after this slice it is ciphertext.
    sites: cdb_db_store_set_enclave, store_domain
    tests: tests/test_enclave_membership_72.c::test_joined_store_page_encrypted_roundtrip

AC4: `enclave_id == 0` or invalid `store_id` returns `CDB_E_INVALID_ARG`.
    sites: cdb_db_store_set_enclave
    tests: tests/test_enclave_membership_72.c::test_set_enclave_invalid_arg

AC5: Enclave not open (`enclave_index(db, enclave_id) < 0`) returns `CDB_E_SECURITY` (never bind a store to a key the session can't derive).
    sites: cdb_db_store_set_enclave
    tests: tests/test_enclave_membership_72.c::test_set_enclave_not_open_security

AC6: Store not found / dropped returns `CDB_E_NOTFOUND`.
    sites: cdb_db_store_set_enclave
    tests: tests/test_enclave_membership_72.c::test_set_enclave_unknown_store_notfound

AC7: Non-empty store (committed entries present — detected via the store_info emptiness signal, e.g. `next_entry_id` advanced past create value or `head_root`/`rev_root` populated) returns `CDB_E_STATE`; the store is not silently half-encrypted.
    sites: cdb_db_store_set_enclave
    tests: tests/test_enclave_membership_72.c::test_set_enclave_nonempty_state

AC8: When a principal context is active, the call is RBAC-gated via `cdb_db_check_perm(db, principal, enclave_id, <write/admin>)` and denied on insufficient permission; no-principal single-user use is allowed.
    sites: cdb_db_store_set_enclave
    tests: tests/test_enclave_membership_72.c::test_set_enclave_rbac_gated

AC9: The call takes the db lock like other `cdb_db_*` enclave calls (consistent serialization under concurrent access).
    sites: cdb_db_store_set_enclave
    tests: tests/test_enclave_membership_72.c::test_set_enclave_takes_db_lock

AC10: Tampering a joined store's enclave page on disk makes the subsequent read fail closed with `CDB_E_SECURITY`.
    sites: cdb_db_store_set_enclave, store_domain
    tests: tests/test_enclave_membership_72.c::test_tampered_enclave_page_fails_closed

AC11: A store never joined (`domain_id==0`) writes its page byte-for-byte identical to pre-change `main` (inert path unchanged).
    sites: store_domain
    tests: tests/test_enclave_membership_72.c::test_inert_store_byte_identical

AC12: After join + close, reopening the db and re-opening the enclave (key_ref) reads the store's records back decrypted (membership persisted in the catalog).
    sites: cdb_db_store_set_enclave, cdb_catalog_set_domain, store_domain
    tests: tests/test_enclave_membership_72.c::test_membership_persists_across_reopen

AC13: Keys remain app-side — no key bytes are written to the DB file or emitted to logs; transient key material is zeroized after use.
    sites: cdb_db_store_set_enclave
    tests: tests/test_enclave_membership_72.c::test_no_key_persisted_or_logged

AC14: Every edited file (`src/cdb_catalog.c`, `src/cdb_catalog.h`, `src/cdb_db.c`, `src/cdb_db.h`) is present as a complete translation unit with all previously-defined declarations still defined, and the project compiles whole; no elision/placeholder/fragment; no stray files. *(non-behavioral — build/integrity gate)*

AC15: The full suite is green under `core-cpu-debug` (ASan+UBSan), including existing crypto / #33 / #42 tests (no regression). *(non-behavioral — CI gate)*

AC16: New test registered in `tests/CMakeLists.txt` and runs under `ctest`. *(non-behavioral — process)*

## 6. Data Classification
- **Encryption key material (`key_ref`-derived keys, transient plaintext keys):** **Restricted.** Supplied by the app `key_provider`, held in memory only; **never** persisted in the DB, never logged; zeroized after use (master §5, `topic-cryptography`).
- **`cdb_store_info.domain_id` (membership metadata):** **Internal.** Non-secret identifier persisted in the catalog; reveals *that* a store is encrypted and under which enclave id, not any key.
- **Stored page contents (user records of a joined store):** **Confidential or higher** (app-dependent) — protected at rest by AEAD once membership is set; the whole point of activating this path.
- **Pages of non-joined (`domain_id==0`) stores:** classification unchanged; remain plaintext-at-rest exactly as before — callers must not assume encryption without an explicit join.

## 7. Security, Privacy & Compliance Requirements
- **Fail closed everywhere** (master §2, `topic-error-handling`): not-open enclave → `CDB_E_SECURITY`; non-empty store → `CDB_E_STATE`; invalid arg → `CDB_E_INVALID_ARG`; unknown store → `CDB_E_NOTFOUND`; auth failure on read → `CDB_E_SECURITY`. No silent half-encryption, no plaintext fallback on a joined store.
- **AEAD only; no new crypto** — reuse existing `pager_seal_page`/`pager_open_page` + enclave machinery (`topic-cryptography`: never roll your own).
- **Keys app-side / least exposure** — never persist keys in the DB, never log them, zeroize transient material (`workflow-secrets`, master §5 redaction).
- **Authorization / complete mediation** — RBAC gate via `cdb_db_check_perm` when a principal is active; binding a store to an enclave the session can't derive is refused (`CDB_E_SECURITY`).
- **Trust boundaries to threat-model in design** (surface only; architect models — `workflow-threat-model`):
  - **On-disk page ↔ reader** — tampered/forged ciphertext (Tampering/Spoofing) → AEAD auth, fail closed (covered by AC10).
  - **Caller ↔ `cdb_db_store_set_enclave`** — privilege escalation / binding to unauthorized enclave (Elevation) → RBAC + open-enclave check.
  - **Retroactive-join gap** — a non-empty store holding plaintext pages joining an enclave would leave mixed plaintext/ciphertext (Information disclosure) → deferred, fails closed `CDB_E_STATE`; flag re-encrypt pass as a future design item.
  - **Catalog persistence ↔ reopen** — stale/forged membership metadata altering which key decrypts a store → integrity of catalog record (existing catalog commit path).
- **Regulatory regime:** none directly invoked by this slice; at-rest confidentiality supports downstream consumers' data-protection obligations (GDPR/HIPAA-class handling if they store personal/health data). No PII/PHI/cardholder data is introduced by this feature itself.
- **Regression mandate** (master §4): the encrypt-on-join behavior must demonstrate red→green (plaintext against `main`, ciphertext after); the tamper and fail-closed paths are negative/abuse tests.

## 8. Assumptions, Risks & Open Questions
- **Assumption** — `store_domain` path (a) returns the persisted `domain_id` once `cdb_catalog_set_domain` commits, with no caching that would serve a stale 0 to the next page write. *Needs confirmation in design.*
- **Assumption** — the store_info emptiness signal (`next_entry_id` vs create value, or `head_root`/`rev_root` populated) is a reliable, committed-only indicator of non-emptiness. **Risk:** mis-detection could allow a half-encrypted join. *Architect/engineer to pin the exact signal.*
- **Assumption** — `cdb_catalog_set_vector`/`cdb_catalog_rename_store` stage-and-commit pattern is the correct, current template to mirror exactly.
- **Open question (DECISION before design)** — exact permission verb for the RBAC gate: write vs admin on the enclave. Spec says `<write/admin>`; architect to choose and document.
- **Open question** — `enclave_id` validity vs `store_id` validity ordering for `CDB_E_INVALID_ARG` vs `CDB_E_SECURITY` precedence when both an unopened enclave and the arg checks could fire; define deterministic precedence so AC4/AC5 are unambiguous.
- **Risk (high, called out by idea)** — file-integrity regression: a prior slice gutted a header via an elision placeholder and broke the build. **Mitigation:** AC14 — whole-file emission verified to compile; all prior declarations retained.
- **Risk** — scope creep into Option B or per-model edits or re-encryption. **Mitigation:** §2 non-goals + scope guard (STOP-and-report).