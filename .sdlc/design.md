# Design — cdb_db.c Coverage Ratchet (#18 increment)

## 0. Nature of the work
Brownfield, **test-only**. Add one hermetic Unity suite (`tests/test_cdb_db_ratchet.c`) that drives the *public* `cdb_db` surface through the in-process `cdb_faultenv` to exercise currently-uncovered error/edge/branch paths in `src/cdb_db.c`, then advance the ratchet floor. Default `src/` diff = **zero** (FR6/AC11). This is a single, tightly-coupled increment — **not parallelizable** across engineers (one test translation unit; the CMake registration line must match it). Returned as a 1-engineer slice.

## 1. Build seam (confirmed from the tree)
- `cdb_add_test(name)` compiles `tests/<name>.c` → exe linked against `combolite` + `combolite_testing` + `unity`, with `-I src/` and `${CDB_WARNINGS}`. Test name node id = `combolite-core:<name>` (matches AC node-id convention; closes Q2).
- **Consequence for reachability:** `cdb_db.c` is compiled *into the library*, so its `static` functions (`set_paths`, `cdb_db_domain_key_cb`, `mark_get`, `load_salts`, `collect_drops`, `drops_add`, `verify_commit_sig`) are **not directly callable**. They are reached **only through public entry points** (open with a crafted base, open over a corrupt/forged faultenv arena, commit→read on the verify path). `cdb_tx_dropped` is public (`src/cdb_db.h:719`) → called directly for its NULL/not-in-tx guards (AC7). The AC `sites:` name the **test functions**, not the production statics; the test functions exercise the named production branches indirectly. (A2: engineer confirms each branch from the coverage report; the *set* is the contract, individual ACs may shift to adjacent uncovered branches.)
- **Ratchet:** `.jev/coverage.toml` holds a single aggregate `line_min` (currently `50`; real ~54%). AC10/FR5 "advance the floor" = bump `line_min` to the engineer-measured post-increment value. Permitted by the non-goal carve-out ("the floor value the ratchet records"). Value is **measured after** the suite lands → sequential, floor-bump depends on the test module.

## 2. Components & interfaces (test-side)
| Component | Interface it drives | Target production branches |
|---|---|---|
| Fixture/arena harness | `cdb_faultenv` + static arenas (mirror `test_db4_cov.c`: `env_arena`, `env_records`, per-db node/free/index arenas, `cdb_db_config`) | open/commit/read plumbing; hermetic in-process state only |
| `test_set_paths_rejects_bad_base` | `cdb_db_open`/path setup with base `"/name"` and an over-long base | `set_paths` empty-dir-part + each `snprintf` overflow → `CDB_E_INVALID_ARG` (AC3) |
| `test_domain_key_cb_null_and_unknown_salt` | public open/key path with `db==NULL`/`key_out==NULL` drivers + a `salt_index` absent from the loaded table | `cdb_db_domain_key_cb` NULL guards → `CDB_E_INVALID_ARG`; `salt_at`==NULL → `CDB_E_CORRUPT` (AC4) |
| `test_marks_and_salts_corrupt_paths` | open over a faultenv arena with a wrong-length marks/salt value and a reserved index (`0` / `CDB_SALT_INDEX_FILE`) | `mark_get` / `load_salts` corrupt-length + reserved-index → `CDB_E_CORRUPT` (AC5) |
| `test_collect_drops_malformed` | replay a crafted journal: rollback `before!=data` / `p>=before`, and > `CDB_TX_MAX_DROPS` ranges | `collect_drops`→`CDB_E_MALFORMED`; `drops_add` cap→`CDB_E_OUT_OF_BUDGET` (AC6) |
| `test_tx_dropped_guards` | **direct** `cdb_tx_dropped(NULL,…)` and on a not-in-tx db | both guard branches → `0`, no deref (AC7) |
| `test_verify_commit_sig_paths` | commit under `CDB_SIGN_EVERY_REVISION`+identity, then read with missing/stripped/short/tampered sig bytes in the arena; and an unsigned commit under a non-signing policy | `verify_commit_sig` → `CDB_E_SECURITY` (each tamper) and `CDB_OK` (non-signing) (AC8) |

**Production-safety invariants (AC9):** every local initialized at declaration; every pointer guarded before deref; for NULL/negative/corrupt paths pass the bad value and **ASSERT the returned status** — never deref a maybe-invalid result. ≥1 explicit negative/abuse test per error class.

## 3. Data flow
Synthetic bytes (journal records, salt/marks entries, commit payloads+signatures) are generated in-process into `cdb_faultenv`-backed files → consumed by the public `cdb_db` read/replay/verify paths → the suite asserts the returned `cdb_status`. No file leaves the fault environment; nothing printed beyond Unity pass/fail; no network, no wall-clock, no threads/heartbeat hooks (AC12). Crypto material = synthetic test keys (confidential-by-convention, ephemeral, never logged/persisted — spec §6/§7).

## 4. Trust boundaries (STRIDE) — **exercised, not re-modeled** (no new boundary; flag only)
Three existing boundaries this suite proves fail-closed:
- **B1 untrusted-journal → `read_record`/`collect_drops`** — **T**ampering/malformed input: corrupt length & mismatched rollbacks must yield `CDB_E_MALFORMED`/`CDB_E_CORRUPT`, never a crash or silent accept (AC5/AC6). **D**oS: > `CDB_TX_MAX_DROPS` bounded → `CDB_E_OUT_OF_BUDGET` (AC6).
- **B2 signed-commit verification (`verify_commit_sig`, spec 12.5)** — **S**poofing/**T**ampering/**E**levation: missing/stripped/short/forged signatures under an active signing identity must fail `CDB_E_SECURITY` (complete mediation on the read path); unsigned-under-unsigned-policy stays `CDB_OK` (AC8). Suite must **not** relax/stub the crypto checks (§7).
- **B3 salt-table / domain-key callback** — **I**nformation disclosure/**T**ampering: reserved/unknown salt index and NULL args → `CDB_E_CORRUPT`/`CDB_E_INVALID_ARG` (AC4/AC5). No key material escapes the fault env.

**R**epudiation out of scope (library-internal); change-management trace (requirement→#18→PR→test→gate verdict) retained per `workflow-issue-tracking`/`std-soc2`.

## 5. Key decisions (ADRs)
- **ADR-1 — Drive statics through the public surface, don't expose them.** `cdb_db.c` statics stay static; the suite reaches their branches via `cdb_db_open`/commit/read over crafted faultenv inputs. Preserves zero-`src`-diff default and attack-surface minimization. *(Consequence: a branch provably not single-handle-reachable joins the ADR-5 ceiling and is dropped, not forced — R1.)*
- **ADR-2 — Hermetic single-coordinator scope; multi-process/heartbeat bodies are the documented ceiling.** Inherits `test_db4_cov.c`'s ADR-5 rationale: no thread hooks → deterministic. Out of scope (spec §2).
- **ADR-3 — FR6 default: no `src/` seam.** Only if a branch is *genuinely* unreachable without a behavior-preserving testability/UB seam (e.g. extern-ing a static, a `pager_coord_guard`-style trampoline) is an edit made — explicitly justified in the PR, referencing the seam (AC11). **This is a GATE REQUEST** (any `src/` edit touches the crypto/recovery boundary → security review + human approval; see §7). Default answer: no.
- **ADR-4 — Floor bump is engineer-measured and gated.** `.jev/coverage.toml` `line_min` is raised to the measured post-increment value only after the suite is green and coverage re-run; the value is not knowable at design time. Separate module, depends on the test module.
- **ADR-5 — One CMake line only.** `tests/CMakeLists.txt` gains exactly `cdb_add_test(test_cdb_db_ratchet)` and nothing else (AC2); kept in the same slice as the test file so the registration can never mismatch the target.

## 6. Test / gate status
Not yet implemented (design phase). Definition of done: `combolite-core:test_cdb_db_ratchet` compiles clean under `${CDB_WARNINGS}`, green and repeatable/order-independent; production-safety gate clean (AC9); `src/cdb_db.c` line coverage strictly > #18 baseline, branch not regressed; ratchet records the raised floor and passes (AC10); behavioral gate's named-site traceability lines up with the test-function names in §2.

## 7. Gate requests awaiting human approval
- **None required for the default path** (test-only, local, reversible — autonomous per `workflow-gated-actions`).
- **Conditional (ADR-3):** *if* a `src/cdb_db.c` seam proves necessary, it is a **gated action** (security-relevant file) → STOP, return the seam diff + UB/testability justification for security-focused review before it lands. Default: not expected.
- Commit/push/PR/merge remain human-gated.

## 8. Further-delegation needs
None. Single translation unit — one engineer slice; cannot be parallelized under batch-atomicity.

## Module manifest

```json
{"modules": [
  {"name": "cdb-db-ratchet-tests", "paths": ["tests/test_cdb_db_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity suite covering single-handle-reachable error/edge/branch paths in src/cdb_db.c (set_paths bad-base, domain_key_cb NULL/unknown-salt, marks/salts corrupt+reserved-index, collect_drops/drops_add malformed+over-budget, cdb_tx_dropped guards, verify_commit_sig tamper/unsigned-policy), with per-class negative/abuse tests asserting returned status; plus the single cdb_add_test(test_cdb_db_ratchet) registration line. Test functions: test_set_paths_rejects_bad_base, test_domain_key_cb_null_and_unknown_salt, test_marks_and_salts_corrupt_paths, test_collect_drops_malformed, test_tx_dropped_guards, test_verify_commit_sig_paths. No src/ change (FR6 default). AC1-AC9, AC12.", "depends_on": []},
  {"name": "ratchet-floor", "paths": [".jev/coverage.toml"], "purpose": "Advance the #18 ratchet floor: after the new suite is green and coverage re-measured, raise line_min to the measured post-increment value so the src/cdb_db.c gain cannot regress; branch coverage not lower. Value is engineer-measured post-build. AC10.", "depends_on": ["cdb-db-ratchet-tests"]}
]}
```