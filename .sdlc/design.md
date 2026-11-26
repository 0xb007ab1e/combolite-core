I have the full picture. The coverage gate is a repo-wide `line_min = 50` floor + no-regression ratchet (`.jev/coverage.toml` → issue #18), **not** a per-file numeric target — answering §8 OQ1. All target branches are reachable from the public API + `cdb_index`/`cdb_pager`/`cdb_faultdev` helpers tests already use, so **no src behavior change / no UB seam** is needed. Here is the design.

---

# Design — `cdb_catalog.c` test-coverage ratchet (refs #18)

## 1. Context & scope

Brownfield, **test-only** increment on existing `combolite-core`. Goal: raise C line coverage of `src/cdb_catalog.c` toward 100% by adding **one** hermetic Unity file `tests/test_cdb_catalog_ratchet.c`, registered by **one** `cdb_add_test` line. No `src/` change. No other `tests/CMakeLists.txt` change. Mirrors the in-memory `cdb_faultdev` + `cdb_pager` fixture of `tests/test_catalog.c`.

This is a verification artifact — the "component" being designed is a **test suite that drives named coverage subjects in `cdb_catalog.c`**, with the parse-untrusted-records path as the security locus.

## 2. Components & interfaces

Single buildable unit: `tests/test_cdb_catalog_ratchet.c`. Internal structure:

**A. Fixture (copied pattern, not shared state).** Own file-scope statics — `cdb_faultdev dev`, `cdb_storage st`, `cdb_pager pager`, `cdb_catalog cat`, page/work/arena buffers — initialized in `setUp`, exactly as `test_catalog.c`. `PAGE_LOG2=12`. Helpers: `init_device()`, `create_db()`, `reopen()`, `create(name,model)`. Every local initialized at declaration; every pointer guarded before deref (AC3). Deterministic, no FS/network/clock (AC2).

**B. Coverage-subject interfaces (public API under test).** Called with valid + NULL/out-of-range args; **every** return `cdb_status` asserted (AC22):
`cdb_catalog_open`, `cdb_catalog_create_store_ex`, `cdb_catalog_rename_store`, `cdb_catalog_set_vector`, `cdb_catalog_set_full_text`, `cdb_catalog_stage_pool`, `cdb_catalog_stage_next_entry`, `cdb_catalog_add_schema`, `cdb_catalog_get_schema`, `cdb_catalog_field_lookup`, `cdb_catalog_field_rename`, `cdb_catalog_create_link_type`, `cdb_catalog_find_link_type`, `cdb_catalog_get_link_type`.

**C. Fault-injection helper (new, test-local) — `record_pages()`.** Reaches the internal `read_record` second-copy branch and `decode_store`/`get_link_type` fail-closed paths **without hard-coded offsets** (§8 risk mitigation). Interface:

```c
/* Resolve both physical pages backing object `id`'s catalog record by
 * rebuilding the body key (01 + u64 id), reading its 16-byte ref, and
 * mapping each logical page id to its phys page. Public deps only:
 * cdb_index + cdb_key + cdb_pager (tests already add src/ to include path). */
static void record_pages(uint64_t id, uint64_t *phys0, uint64_t *phys1);
```

Flow: open the body index at `pager.catroot.body_root` → build `01 + cdb_key_u64(id)` → `cdb_index_get` → ref (two big-endian u64 logical ids) → `cdb_pager_lookup(lid)->phys` for each. Then `cdb_faultdev_flip_bit(phys*PAGE + off, bit)` damages one or both copies. This is the same discipline existing redundancy tests use (`cdb_pager_lookup` on roots), extended to record pages.

**D. `main()` / `RUN_TEST` registrations** — one per test function below.

## 3. Data flows

```
test fn → public cdb_catalog_* (cat->page scratch)
             │
   get/load  ▼
        load_store → get_either ─(CORRUPT)→ mirror tree   [redundancy layer 1: tree copies]
             │            └→ k_object/k_name (cdb_key)
             ▼
        read_record ──copy0──(missing/wrong-type/CORRUPT)──► copy1   [redundancy layer 2: record copies]
             │ (cat->page)                                     │
             ▼                                                 ▼
        decode_store / get_link_type  ── value parse ──► CDB_OK | CDB_E_CORRUPT | CDB_E_NOT_FOUND
             ▲
  fault:     └─ record_pages(id) → cdb_pager_lookup → cdb_faultdev_flip_bit(phys page)
```

Durability flows (`stage_*`): records change but **no commit**; staged effect proven durable by the caller doing a `cdb_pager_commit` + `reopen()` and re-reading via `get_store` (AC6/AC7).

## 4. Trust boundaries (STRIDE)

One boundary matters here: **on-disk serialized catalog records → in-memory structs**, crossed by `read_record` → `decode_store` / `cdb_catalog_get_link_type`. Input is **untrusted, possibly-corrupt** (media damage, torn writes). The suite is the proof these fail closed.

| STRIDE | Threat at the boundary | Existing control (src) | Test obligation (this suite) |
|---|---|---|---|
| **T**ampering | Bit-flipped record page / value payload yields OOB read or silent wrong struct | page CRC in `cdb_pager_read`; `cdb_value_validate` before field reads; `payload_len>MAX` / `type!=` guards in `decode_store`/`get_link_type`; second-copy + mirror-tree redundancy | **AC17**: flip primary record page → serve from copy 2 (`read_record` loop); flip **both** → `CDB_E_CORRUPT`, no crash/garbage (fail-closed) |
| **I**nfo disclosure | Over-long name/settings copied past bounds | `name.payload_len > CDB_CATALOG_NAME_MAX`, `encoded_len > *_MAX` → `CDB_E_CORRUPT` before `memcpy` | happy-path round-trips exercise bound checks on every `get_store`/`get_link_type` (B) |
| **E**oP (kind confusion) | Link-type ID read as store, or vice-versa → type confusion | `F_KIND` check → `CDB_E_NOT_FOUND` | **AC5**: `get_link_type` on a store-ID → `NOT_FOUND`; store path symmetric |
| **D**oS | Malformed length loops/over-reads | validated length bounds reads | corrupt-both path returns bounded error, not hang (AC17) |
| **S**poofing / **R**epudiation | ID counter rollback reuses an object ID after root-slot loss | body-held `KEY_NEXT_ID` raised above root-slot counter in `cdb_catalog_open` | **AC18**: damage newest root slot → open recovers higher counter from body → no ID reuse |

Argument-validation sub-boundary (public API ← caller): NULL/oversize/out-of-range must return a defined status, asserted (AC12/AC13/AC8/AC9/AC10/AC16/AC22) — fail-closed, guards-before-deref.

## 5. ADRs (key decisions)

- **ADR-001 — No `src/` behavior change; no testability/UB seam.** Every target branch (incl. `read_record` second-copy, `decode_store`/`get_link_type` corrupt paths, `cdb_catalog_open` next-id recovery) is reachable from the public API plus `cdb_index`/`cdb_pager`/`cdb_faultdev` — all legitimate existing test dependencies (`test_catalog.c` already uses `cdb_pager_lookup` + `cdb_faultdev_flip_bit`; tests add `src/` to the include path). **Decision: zero src edits.** Resolves §8 Assumption + Risk. If the engineer finds a branch genuinely unreachable without a seam, they must **stop and surface it** (AC21), not edit `src/`; such a line is accepted as defensive/unreachable under the ratchet (100% is direction, not floor).

- **ADR-002 — Coverage oracle = repo-wide `line_min` floor + no-regression ratchet, not a per-file target.** `.jev/coverage.toml` sets `line_min = 50` (interim §4 waiver, issue #18, expiry 2027-02-12); the gate asserts measured line coverage ≥ floor and does not regress. There is **no** numeric per-file floor for `cdb_catalog.c`. Adding tests only raises coverage. **Decision: AC20's "no-regression + measurable rise" reading is correct**; do not fabricate a per-file number. Resolves §8 OQ1.

- **ADR-003 — Dynamic record-page location for fault injection (`record_pages` helper).** Never hard-code page offsets. Rebuild the `01+id` body key (public `cdb_key`), read the ref via `cdb_index_get`, map logical→phys via `cdb_pager_lookup`, then `cdb_faultdev_flip_bit`. Keeps AC17 deterministic across page-format changes. Resolves §8 layout-sensitivity Risk.

- **ADR-004 — Single-file, single-slice decomposition.** One shared `.c` file holds all 16 behavioral tests; **parallel-edit atomicity (master §1)** forbids splitting them across concurrent sub-slices that share the file. The suite is one module; the one-line `cdb_add_test(test_cdb_catalog_ratchet)` registration is part of that same slice (AC1: exactly one added line, no other `CMakeLists` change).

- **ADR-005 — Behavioral-gate `sites` mapping for a test-only PR.** Diff-bearing site = the new test file (named first in every `sites:` line); the named `src` symbol is the coverage subject the test drives, which shows no diff. **Decision: keep each test function name verbatim** from the spec's `tests:` sub-lines so named-site traceability lines up; the coverage-ratchet gate config must accept the new test function as the diff-bearing site (§8 OQ2 — a gate-config expectation, not a spec change).

## 6. AC → test-function traceability (names fixed to spec `tests:` lines)

| AC | Test function (verbatim) | Coverage subject(s) |
|---|---|---|
| AC4 | `test_cat_ratchet_link_type_roundtrip` | `cdb_catalog_create_link_type`, `cdb_catalog_find_link_type`, `cdb_catalog_get_link_type` |
| AC5 | `test_cat_ratchet_link_type_kind_mismatch` | `cdb_catalog_get_link_type` |
| AC6 | `test_cat_ratchet_stage_pool` | `cdb_catalog_stage_pool` |
| AC7 | `test_cat_ratchet_stage_next_entry` | `cdb_catalog_stage_next_entry` |
| AC8 | `test_cat_ratchet_set_vector` | `cdb_catalog_set_vector` |
| AC9 | `test_cat_ratchet_set_full_text` | `cdb_catalog_set_full_text` |
| AC10 | `test_cat_ratchet_create_store_ex_vector` | `cdb_catalog_create_store_ex` |
| AC11 | `test_cat_ratchet_field_rename` | `cdb_catalog_field_rename` |
| AC12 | `test_cat_ratchet_field_lookup_guards` | `cdb_catalog_field_lookup` |
| AC13 | `test_cat_ratchet_open_null_guards` | `cdb_catalog_open` |
| AC14 | `test_cat_ratchet_reserved_name_edges` | `cdb_catalog_create_store_ex` |
| AC15 | `test_cat_ratchet_get_schema_buffer` | `cdb_catalog_get_schema` |
| AC16 | `test_cat_ratchet_add_schema_edges` | `cdb_catalog_add_schema` |
| AC17 | `test_cat_ratchet_record_corrupt_fallback` | `read_record`, `decode_store` (via `record_pages` fault helper) |
| AC18 | `test_cat_ratchet_next_id_recovery` | `cdb_catalog_open` |
| AC19 | `test_cat_ratchet_rename_edges` | `cdb_catalog_rename_store` |

Non-behavioral: AC1/AC2/AC3 (file/fixture/clean-build), AC20/AC21/AC22 (ratchet, no-src-change, assert-discipline) — process/gate, no sub-line.

## 7. Test/gate status

- Design only; no code written (architect phase). No gated action taken.
- Gate posture: suite must build clean under `${CDB_WARNINGS}` (AC3), run green locally, and leave `line_min` non-regressing (ADR-002). Engineer runs the local coverage harness before any commit; **commit/push/PR remain human-gated** (`workflow-gated-actions`).

---

## MODULE MANIFEST

```json
{"modules": [
  {"name": "test_cdb_catalog_ratchet", "paths": ["tests/test_cdb_catalog_ratchet.c"], "purpose": "New hermetic Unity suite raising src/cdb_catalog.c line coverage toward 100%: cdb_faultdev/cdb_pager fixture (copied from test_catalog.c pattern); a record_pages() helper that rebuilds the 01+id body key via cdb_index/cdb_key, reads the 16-byte ref, and maps logical->phys via cdb_pager_lookup for deterministic fault injection with cdb_faultdev_flip_bit; the 16 behavioral tests named verbatim per AC4-AC19 (link-type lifecycle + kind-mismatch, stage_pool, stage_next_entry, set_vector, set_full_text, create_store_ex vector, field_rename, field_lookup guards, open NULL guards, reserved-name edges, get_schema buffer, add_schema edges, record corrupt second-copy fallback, next-id recovery, rename edges); every local initialized at declaration, every pointer guarded before deref, every negative/NULL/abuse path asserts the returned cdb_status (AC22); plus the single cdb_add_test(test_cdb_catalog_ratchet) registration line in tests/CMakeLists.txt (AC1 - the only permitted CMakeLists edit, no other line changed). No src/ behavior change (ADR-001).", "depends_on": []}
]}
```

**Returned summary** — Design for a single-slice, test-only coverage ratchet on `src/cdb_catalog.c`. Decisions: no src change / no UB seam (ADR-001), gate oracle is repo-wide `line_min=50` floor + no-regression not a per-file number (ADR-002), dynamic `cdb_pager_lookup`-based fault injection (ADR-003), single-file atomic slice (ADR-004), diff-bearing site = new test file with spec-verbatim function names (ADR-005). Trust boundary = untrusted on-disk record parse; STRIDE covered with fail-closed abuse paths (AC17/AC18). All §8 open questions resolved. **No further delegation needed** (one engineer slice). **No gate requests pending** (design phase, nothing irreversible). Engineer implements the one module above; commit/PR stay human-gated.