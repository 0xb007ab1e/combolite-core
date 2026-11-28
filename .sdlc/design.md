Design complete and grounded in the actual code. Full design at `.sdlc/design.md`; summary + the mandatory manifest below.

## Design summary

**The gap, confirmed in code:** `store_domain()` (cdb_db.c:304) reads `sinfo.domain_id`; central tagging (cdb_db.c:2448) engages AEAD when `r.domain_id != 0` + open key, failing closed `CDB_E_SECURITY` otherwise. Nothing writes `domain_id` → always 0 → all plaintext. Slice adds the one write.

**Two new symbols + one test:**
- `cdb_catalog_set_domain(cat, store_id, domain_id)` — mirrors `cdb_catalog_set_vector` exactly (`load_store`→dropped-check→set field→`save_store`→`finish`); unknown/dropped ⇒ `CDB_E_NOT_FOUND`.
- `cdb_db_store_set_enclave(db, store_id, enclave_id)` — locked wrapper → static `_in`, deterministic check order: `INVALID_ARG` (null/0 args) → `CDB_E_SECURITY` (`enclave_index<0`) → RBAC `CDB_PERM_WRITE` when `db->has_identity` → `NOT_FOUND` (missing/dropped) → `CDB_E_STATE` (non-empty) → persist via mutator.

**Open questions resolved:** RBAC verb = `CDB_PERM_WRITE` (ADR-2); precedence INVALID_ARG→SECURITY→RBAC→NOTFOUND→STATE (ADR-3); emptiness = `head_root==0 && rev_root==0 && next_entry_id==baseline`, conservative/fail-closed (ADR-4, engineer pins baseline from `create_store`). Active principal = `db->has_identity`/`db->active_identity.principal_id`; perm masks in `include/combolite/cdb_crypto.h`.

**STRIDE:** page↔reader (AEAD auth, fail closed), caller↔API (RBAC + open-enclave requirement), retroactive-join (emptiness ⇒ `CDB_E_STATE`, re-encrypt deferred), keys stay app-side/never persisted.

**Integrity:** all four TUs emitted whole (ADR-5) — mitigates prior header-gutting regression.

**Module decomposition:** three modules, dependency-ordered, **file-level disjoint paths** (whole-file edits demand file-granular disjointness, not directory). `catalog` (no deps) → `db_api` (depends catalog) → `test` (depends db_api). Site names (`cdb_catalog_set_domain`, `cdb_db_store_set_enclave`, `store_domain`) already match ideation `sites:` — no fix-up.

```json
{"modules": [
  {"name": "catalog_set_domain", "paths": ["src/cdb_catalog.c", "src/cdb_catalog.h"], "purpose": "NEW catalog mutator cdb_catalog_set_domain(cat, store_id, domain_id): set cdb_store_info.domain_id and stage+commit, mirroring cdb_catalog_set_vector exactly (load_store, dropped-check, set field, save_store, finish); unknown/dropped store => CDB_E_NOT_FOUND. Files emitted WHOLE, all prior declarations retained.", "depends_on": []},
  {"name": "db_store_set_enclave", "paths": ["src/cdb_db.c", "src/cdb_db.h"], "purpose": "NEW public API cdb_db_store_set_enclave(db, store_id, enclave_id): locked wrapper + static _in; deterministic fail-closed order INVALID_ARG(null/0 args) -> SECURITY(enclave_index<0) -> RBAC CDB_PERM_WRITE when db->has_identity -> NOT_FOUND(missing/dropped) -> STATE(non-empty via head_root/rev_root/next_entry_id oracle) -> persist via cdb_catalog_set_domain. store_domain stays unchanged; no per-model edits. Files emitted WHOLE, all prior declarations retained.", "depends_on": ["catalog_set_domain"]},
  {"name": "test_enclave_membership", "paths": ["tests/test_enclave_membership_72.c", "tests/CMakeLists.txt"], "purpose": "NEW deterministic behavioral test proving encrypt-on-join + round-trip (red->green), tamper fails closed CDB_E_SECURITY, every fail-closed status (INVALID_ARG/SECURITY/NOTFOUND/STATE), RBAC gate, db-lock, inert byte-identical, and membership persistence across db reopen + enclave re-open; registered via cdb_add_test in tests/CMakeLists.txt.", "depends_on": ["db_store_set_enclave"]}
]}
```

**Status:** design + ADRs done; no gates run (design phase); no gate requests pending. No further delegation needed — three small sequential modules, one engineer slice each. Scope guard intact (no Option B, no per-model edits, no re-encryption, no ring/#33/#42 touch).