Analysis complete. I have full understanding of the pager, the test harness (faultdev storage + exposed `cdb_pager` struct enabling white-box setup), the enclave/session mock idioms, and the malformed CMake ratchet region to avoid. Here is the design.

---

# Design — #18 coverage ratchet: `src/cdb_pager.c` test increment

## 1. Context & constraints (what shapes every decision)

- **Brownfield, test-only.** Deliverable = ONE new hermetic Unity file `tests/test_cdb_pager_ratchet.c` + exactly ONE `cdb_add_test(test_cdb_pager_ratchet)` line appended to `tests/CMakeLists.txt`. **No production diff** to `src/cdb_pager.c` (AC11 oracle: `git diff --stat src/cdb_pager.c` empty).
- **White-box is sanctioned.** The full `cdb_pager` struct is defined in `cdb_pager.h` (all fields public). Existing `test_pager.c` already pokes internals (`p.depth`, backing `current[]` bytes). This is the key lever: a test can **stage internal state then call a public entry** to reach a `static` helper's error branch — no seam, no src edit.
- **Harness to reuse verbatim** (do NOT reinvent): `cdb_faultdev` storage over static `current/durable/log` buffers; `settings()`/`create()` helpers; `mock_enclave_key_cb` / `mock_salt_assign` / `mock_precommit` crypto-session idioms (test_pager.c lines ~951–979). Hermetic, deterministic, no network/wall-clock.
- **Gate-friction discipline (FR5):** every local initialized at declaration; every pointer guarded before deref; NULL/negative paths pass the bad input then `ASSERT` the returned `cdb_status`; synthetic data only.
- **Malformed CMake region** (~lines 234–273, duplicated ratchet block) is **out of scope** — append one line only, do not "fix" surrounding lines.

## 2. Components & interfaces

Single engineer slice. Internally the file is organized as cohesive test groups, each mapping to one or more ACs. The **System Under Test** is the existing public pager API (`cdb_pager_*`); the test file is the **driver + oracle**.

| Test group (function) | AC | Drives (branch/path) | Technique → asserted status |
|---|---|---|---|
| `test_null_arg_guards` | AC4 | open/create NULL `p/st/cfg/h`; `read_wsring_region`/`wsring_publish` NULL args; `set_crypto(NULL,…)`, `cache_wipe_domain(NULL,…)` | pass NULL → `CDB_E_INVALID_ARG`; void fns → no-crash (ASan-clean) |
| `test_read_only_guards` | AC5 | set `p.read_only=1` then alloc/write/free/commit/reclaim_tail/compact/wsring_publish | each → `CDB_E_READ_ONLY` |
| `test_not_found_states` | AC6 | read/write/free/lookup on lid 0, unallocated lid, freed lid | → `CDB_E_NOT_FOUND` |
| `test_unsupported_geometry` | AC7 | `cdb_header_create` with `min/max_page_log2 != default` / `page_mode!=0` / non-CRC32C, then `cdb_pager_open` | → `CDB_E_UNSUPPORTED` |
| `test_invalid_arena` | AC7 | config with undersized `arena_size` / `node_cap < MAX_DEPTH+2` | → `CDB_E_INVALID_ARG` |
| `test_enclave_auth_fail_closed` | AC8 | write enclave page (`domain_id>0`, AEAD) via session; flip a ciphertext byte in `current[]`; `cdb_pager_read` | tampered AEAD → `CDB_E_SECURITY` (never plaintext) |
| `test_sealed_missing_key_security` | AC8 | sealed/tamper-evident or enclave path with domain-key cb revoked / integrity key absent | → `CDB_E_SECURITY` |
| `test_freelist_double_free_corrupt` | AC9 | pre-seed `p.cfg.free_list[0]` covering `e.phys`, set `p.free_len`; `cdb_pager_free(lid)` → `free_push` overlap | → `CDB_E_CORRUPT` |
| `test_freelist_full` | AC9 | tiny `free_cap`; force `free_push` insert past cap (via write/free or staged list) | → `CDB_E_BUFFER_TOO_SMALL` |
| `test_freelist_merge_normalize` | AC9 | contiguous same-commit frees (merge-before/after), reusable-now `free_normalize` via commit boundary | `CDB_OK` + list-length asserts |
| `test_private_mode_write_free` | AC9 | `cdb_pager_set_private(overlay)`; write (new + in-place `CDB_ANCHOR_PRIVATE`) and free | `CDB_OK`; overlay page present |
| `test_tree_grow_node_cache_full` | AC9 | 512B pages, drive `grow`; mark all cache nodes dirty → `take_slot` exhaustion | grow `CDB_OK`; cache-full → `CDB_E_BUFFER_TOO_SMALL` |
| `test_wsring_absent` | AC9 | header with no WRITESET_RING region anchor; `read_wsring_region` | → `CDB_E_NOT_FOUND` |
| `test_wsring_corrupt` | AC9 | region `size_hint` 0 / > page / > cap / anchor `< data_start`, or short read | → `CDB_E_CORRUPT` |
| `main` | AC1–3 | `UNITY_BEGIN` / `RUN_TEST` × all / `UNITY_END` | Unity exit 0, deterministic |

**Interface contract:** every `RUN_TEST` function is `void(void)`, uses the shared `setUp`/`tearDown` (re-init faultdev + cfg each test → order-independence, AC3). No function escapes the file (static). Target name `test_cdb_pager_ratchet` is the exact `tests:` site in every AC — kept consistent.

## 3. Data flow

```
static buffers (current/durable/log)  ──cdb_faultdev_init──▶  cdb_storage st
                                                                   │
caller arena/nodes/free_list ──cdb_pager_config cfg──┐             │
                                                     ▼             ▼
test fn: [optional white-box stage of p.* / current[]] ─▶ cdb_pager_<op>(p,…)
                                                     │
                                                     ▼
                                      TEST_ASSERT_EQUAL_INT(expected_status, actual)
```
All data synthetic, in-memory; crypto keys = hardcoded test vectors (internal, non-secret). No prod data, no FS beyond the existing harness, no secret printed.

## 4. Trust boundaries — STRIDE (what the suite *proves* about the existing boundary)

The sole boundary exercised is **untrusted on-disk storage → pager** (the page bytes are attacker-tamperable). No new boundary is introduced (test-only).

| STRIDE | Threat at the boundary | Proven by |
|---|---|---|
| **S**poofing | wrong-domain key resolves a page | `test_sealed_missing_key_security`: revoked/absent key → `CDB_E_SECURITY` |
| **T**ampering | ciphertext/CRC flipped on disk | `test_enclave_auth_fail_closed` (AEAD→`SECURITY`), `test_wsring_corrupt`, existing read_page `CDB_E_CORRUPT` |
| **R**epudiation | n/a (no audit surface here) | — |
| **I**nfo disclosure | plaintext returned after auth failure | `test_enclave_auth_fail_closed`: asserts status, **never** reads payload on failure (fail-closed, ADR-002/#72 CR5) |
| **D**oS | oversized free chain / ring region | `test_freelist_full`, `test_wsring_corrupt` bound checks → typed reject |
| **E**levation | write on read-only / commit in private mode | `test_read_only_guards`, private-mode `CDB_E_STATE` paths |

Verdict: the suite is an abuse-path **verification** artifact; it strengthens evidence for ADR-002's fail-closed enclave boundary without widening attack surface (FR: no new public API/endpoint/dep/privilege).

## 5. ADRs (key decisions)

- **ADR-R1 — No production seam; accept partial-toward-100%.** The exposed `cdb_pager` struct makes nearly every `static` error branch reachable by white-box state-staging + a public call. Therefore commit to **zero diff** in `src/cdb_pager.c` (AC11 empty-diff arm). If a specific branch (e.g. deep `MAX_DEPTH` overflow, `MAX_CHAIN` cycle) proves unreachable without a large/slow setup or a UB seam, **skip it and bank the lower-cost branches** rather than edit src. Any genuinely-unavoidable seam is escalated to the architect before landing (FR4) — none anticipated.
- **ADR-R2 — Reuse test_pager.c infrastructure, new file.** Copy the faultdev/settings/mock-crypto idioms into the new file (self-contained; no shared mutable state with test_pager.c, which keeps AC3 determinism and avoids touching other files). Do **not** refactor shared helpers out — that would touch existing tests (out of scope).
- **ADR-R3 — Enclave fail-closed via ciphertext mutation.** Drive AC8 by sealing a real enclave page then flipping a byte in the backing `current[]` buffer (same corruption idiom test_pager.c uses for anchor pages), proving the `enclave && s==CDB_E_CORRUPT → CDB_E_SECURITY` elevation at the trust boundary. Second case: revoke the domain-key callback → `CDB_E_SECURITY` on the sealed path.
- **ADR-R4 — Geometry rejection via header-level construction.** AC7 bypasses `cdb_pager_create`'s normalization by building a `cdb_header` with bad `min/max_page_log2`/`page_mode`/`checksum_alg` through `cdb_header_create`, then `cdb_pager_open` → `CDB_E_UNSUPPORTED`; arena/node-cap undersize → `CDB_E_INVALID_ARG` through a shrunk `cfg`.
- **ADR-R5 — Append-only CMake registration.** One `cdb_add_test(test_cdb_pager_ratchet)` line appended at the file tail; the pre-existing malformed ratchet block is left untouched (defer to a separate issue per spec OQ). References `#18` in both the test file header comment and near the registration (FR6/AC13).

## 6. Risks

- **Ratchet oracle assumption (AC10):** strict per-file line-coverage increase vs. baseline is the pass gate — confirmed as the measured oracle; the suite targets breadth of uncovered branches to move the number, not a fixed %.
- **Hard-to-reach branches:** mitigate with smallest geometry (512B pages) and white-box staging; partial is acceptable (ADR-R1).
- **Determinism:** `setUp` re-inits all state per test → no order/shared-state dependence (AC3).

---

## MODULE MANIFEST

```json
{"modules": [
  {"name": "test_cdb_pager_ratchet", "paths": ["tests/test_cdb_pager_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity suite raising C line coverage of src/cdb_pager.c toward 100% via white-box state-staging over the public pager API (faultdev storage + mock enclave/session idioms): NULL/arg guards (AC4), read-only guards (AC5), not-found/released states (AC6), unsupported-geometry + invalid-arena rejection (AC7), enclave AEAD fail-closed + missing-key CDB_E_SECURITY (AC8), free-list double-free/full/merge/normalize, private-mode write/free, tree grow + node-cache-full, and write-set-ring absent/corrupt/publish-guard paths (AC9); registered by exactly one appended cdb_add_test(test_cdb_pager_ratchet) line (AC2), references #18 (FR6). No production diff to src/cdb_pager.c (AC11).", "depends_on": []}
]}
```

**Single engineer slice** — the one new test file and its single CMake registration line are an inseparable atomic unit (parallel-edit atomicity: they must land together; `src/cdb_pager.c` is read-only reference, not an edited path). No further delegation needed.

## Returned status
- **Built (design only):** component/interface map, data flow, STRIDE over the untrusted-storage→pager boundary, 5 ADRs, module manifest (1 module, disjoint paths, dependency order).
- **Tests/gates:** none run (design phase). Target suite `combolite-core:test_cdb_pager_ratchet` must satisfy AC1/AC3 (strict-warnings + ASan/UBSan clean, deterministic) and AC10 (strict coverage increase) at implementation.
- **Gate requests awaiting human approval:** none (autonomous design work; no commit/push/deploy performed). No production seam proposed (ADR-R1).
- **Further-delegation needs:** none.