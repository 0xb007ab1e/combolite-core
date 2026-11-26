# Requirements Spec — `cdb_index.c` Test-Coverage Ratchet (#18)

## 1. Problem & business outcome
`src/cdb_index.c` (B+tree ordered index over the pager) carries error/edge/branch paths not exercised by the existing suite. Untested corruption-handling and invalid-argument paths are exactly where a parser of untrusted on-disk bytes fails silently or unsafely. **Outcome:** raise C **line coverage** of `src/cdb_index.c` toward 100% under the #18 ratchet, with the ratchet floor moving up and never regressing. Success metric: measured line-coverage of `src/cdb_index.c` strictly greater than the current recorded ratchet baseline after this change, trending to ≥ the module target; zero new gate failures.

## 2. Scope & non-goals
**In scope**
- One **new** hermetic Unity test file (`tests/test_cdb_index_ratchet.c`) registered with a single `cdb_add_test(...)` line.
- Targeted tests for the remaining uncovered **error / edge / branch** paths of `src/cdb_index.c`: public API argument validation, corrupt-page decode paths, overflow-chained values, splits/root-growth/collapse, and the internal test hook.
- Explicit **negative / abuse-path** tests (NULL / negative / corrupt inputs).

**Non-goals**
- **No `src/` behavior change.** A source edit is allowed *only* for a genuine testability/UB seam, and then it must be called out explicitly as a flagged deviation with justification (default: none).
- No edit to `tests/CMakeLists.txt` beyond the added `cdb_add_test` line(s).
- No new coverage of modules other than `cdb_index.c` as a goal (incidental coverage is fine).
- No benchmarking, fuzzing-infra, or CI-config changes.
- No refactor of existing tests.

## 3. Stakeholders & users
- **Author / owner of change:** engineer on combolite-core (john.annis@fablabfortsmith.org).
- **Consumers:** combolite-core maintainers; the coverage-ratchet gate (#18) as the automated sign-off authority.
- **Sign-off:** reviewer per `workflow-code-review`; the ratchet gate verdict is merge-blocking.

## 4. Functional requirements
Each is independently testable.

- **FR1 — New registered test file.** Add `tests/test_cdb_index_ratchet.c` and register it via `cdb_add_test`; it builds and runs under the existing harness.
- **FR2 — Public-API invalid-argument paths.** Exercise every early-return validation branch of `cdb_index_put`, `cdb_index_drop`, and `setup`/`cdb_index_create`/`cdb_index_open` (missing/under-sized work memory, over-long key, over-size value, NULL-with-nonzero-length, too-small page, wrong page type).
- **FR3 — Corrupt-page decode paths.** Drive `view_node`, `view_entry`, `read_node`, `expand`, and `descend` into their `CDB_E_CORRUPT` returns using crafted/fault-injected pages (bad level/prefix/heap bounds, bad slot offset, bad varint, missing/mistyped node page, over-deep tree, empty interior node).
- **FR4 — Overflow-chained values.** Put/get/next/delete/drop values above the inline limit so chained-value branches (`in_chain`, `cdb_overflow_*` call sites, chained read in `cdb_index_get`/`cdb_index_next`) are executed.
- **FR5 — Structural mutation paths.** Force leaf and interior splits, root growth (`split_root`), multi-level propagation (`propagate`), and `collapse_root` via sufficient inserts/deletes.
- **FR6 — Lookup / cursor edge paths.** `cdb_index_get` with key-not-found, `CDB_E_BUFFER_TOO_SMALL` (value larger than `vcap`), and cursor iteration across leaf boundaries and buffer-too-small retry.
- **FR7 — Internal test hook.** Exercise `cdb_index_common_prefix_for_test` including the `b - a < 2` guard and prefix-flag-off case (#17 regression stays covered).
- **FR8 — Ratchet advances.** Recorded line-coverage floor for `src/cdb_index.c` is raised to the new measured value; the suite as a whole stays green.

## 5. Acceptance criteria
Oracle per requirement. Behavioral ACs name the **site** the change touches (a new test function) and the **test** id; a coverage-delta AC is a measurement oracle.

AC1: `tests/test_cdb_index_ratchet.c` exists, contains a `cdb_add_test(test_cdb_index_ratchet)` registration in `tests/CMakeLists.txt`, configures, builds, and the test binary runs with all Unity assertions passing.
    sites: test_cdb_index_ratchet.c:main
    tests: ctest::test_cdb_index_ratchet

AC2: Given `cdb_index_put` called with (a) `key==NULL && klen>0`, (b) `val==NULL && vlen>0`, (c) `klen > ix->max_key`, (d) `vlen > UINT32_MAX` — each returns `CDB_E_INVALID_ARG` (asserted on the returned status).
    sites: test_put_invalid_args
    tests: ctest::test_cdb_index_ratchet

AC3: Given `setup`/`cdb_index_create`/`cdb_index_open` with `w==NULL`, `w->bytes==NULL`, `w->entries==NULL`, under-sized `bytes_size`, under-sized `entries_cap`, and a page capacity `< 64` — each returns `CDB_E_INVALID_ARG`; and `cdb_index_open` on a non-`INDEX_NODE` page returns `CDB_E_CORRUPT`.
    sites: test_setup_open_invalid
    tests: ctest::test_cdb_index_ratchet

AC4: Given a node page mutated to violate a `view_node` invariant (level ≥ depth limit, prefix > max, header+dir past heap, heap past capacity), a read through that node returns `CDB_E_CORRUPT` and performs no out-of-bounds read (clean under sanitizers).
    sites: test_corrupt_view_node
    tests: ctest::test_cdb_index_ratchet

AC5: Given a node page with a bad slot offset, a malformed key/value varint, or a truncated value/child, `view_entry` reached via get/cursor/expand returns `CDB_E_CORRUPT`.
    sites: test_corrupt_view_entry
    tests: ctest::test_cdb_index_ratchet

AC6: Given a child/root pointer to a missing page or a wrong-type page, `read_node` returns `CDB_E_CORRUPT` (NOT_FOUND remapped); given an empty interior node or a tree exceeding `CDB_INDEX_MAX_DEPTH`, `descend`/`cdb_index_get` returns `CDB_E_CORRUPT`.
    sites: test_corrupt_read_node_descend
    tests: ctest::test_cdb_index_ratchet

AC7: Given a value above the inline limit, put→get returns the exact bytes via the overflow-chain path; replacing it frees the old chain; delete and drop of a chained entry succeed (`*found==1`, status `CDB_OK`), exercising the `in_chain`/`cdb_overflow_*` branches.
    sites: test_overflow_values
    tests: ctest::test_cdb_index_ratchet

AC8: Given enough inserts to force leaf split, root growth, and multi-level propagation, then deletes that empty nodes, the index remains consistent (all inserted keys retrievable before deletion, absent after) and `split_root`/`propagate`/`collapse_root` are executed.
    sites: test_split_and_collapse
    tests: ctest::test_cdb_index_ratchet

AC9: `cdb_index_get` for an absent key sets `*found==0` with `CDB_OK`; for a present value larger than `vcap` sets `*found==1`, sets `*vlen` to the needed size, and returns `CDB_E_BUFFER_TOO_SMALL`; a cursor walk across a leaf boundary with an undersized buffer returns `CDB_E_BUFFER_TOO_SMALL` without advancing, then succeeds on retry.
    sites: test_get_cursor_edges
    tests: ctest::test_cdb_index_ratchet

AC10: `cdb_index_drop(NULL,…)` and an index with `pager==NULL` return `CDB_E_INVALID_ARG`; drop with `root==0` returns `CDB_OK`; a drop over a corrupt/over-deep subtree returns `CDB_E_CORRUPT`.
    sites: test_drop_paths
    tests: ctest::test_cdb_index_ratchet

AC11: `cdb_index_common_prefix_for_test` returns 0 when `b - a < 2`, when `level != 0`, and when the prefix flag is off; returns the shared-prefix length (capped at `CDB_INDEX_MAX_PREFIX`) on a prefix-enabled leaf with ≥2 entries — with no pointer-overflow UB for `b==0` (clean under UBSan).
    sites: test_common_prefix_hook
    tests: ctest::test_cdb_index_ratchet

AC12: Measured line coverage of `src/cdb_index.c` after this change is strictly greater than the pre-change recorded ratchet baseline, and the #18 ratchet gate reports PASS (no coverage regression on any module). Oracle: lcov/gcov delta on `src/cdb_index.c` vs. the recorded baseline.

AC13: No file under `src/` is modified (git diff for `src/` is empty) **unless** a flagged testability/UB seam is explicitly justified in the PR description; `tests/CMakeLists.txt` diff contains only added `cdb_add_test` line(s). Oracle: `git diff --name-only` scoped to `src/` and a line-level diff review of `tests/CMakeLists.txt`.

AC14: Tests are hermetic — no network, no wall-clock/RNG dependence, no shared mutable state across tests, synthetic data only (in-memory fault device + arenas as in `tests/test_index.c`); the suite passes deterministically on repeated runs. Oracle: two consecutive clean runs produce identical pass results.

AC15: Gate-hygiene coding rules hold in the new file: every local initialized at declaration, every pointer guarded before deref, and NULL/negative-path tests pass NULL/invalid then ASSERT the returned status. Oracle: static-analysis/lint gate clean on the new file + reviewer check.

## 6. Data classification
- **Source code & test fixtures** — *internal*. Synthetic keys/values only.
- **On-disk index page bytes parsed by `view_node`/`view_entry`** — treated as *untrusted input* within tests (crafted corrupt pages), not sensitive data.
- **No** PII / PHI / cardholder / restricted data is touched. No real/production data enters tests (master §5; `std-privacy` minimization satisfied by construction).

## 7. Security, privacy & compliance requirements
- **Negative / abuse-path coverage is mandatory** (master §4): each invalid-arg and corruption branch is asserted to **fail closed** (`CDB_E_INVALID_ARG` / `CDB_E_CORRUPT`, never a successful parse or OOB read).
- **Trust boundary to threat-model (flag only, for design phase):** the index-node page decoder (`view_node`, `view_entry`, `read_node`) is an untrusted-bytes → in-memory parser (tampering / malformed-input, STRIDE T/I). This spec surfaces it for the architect; the tests prove the fail-closed contract but do not replace a parser threat model.
- **Sanitizer-cleanliness:** corrupt-page and `b==0` prefix cases must run clean under ASan/UBSan (no OOB, no pointer-overflow UB) — consistent with the #17 fix.
- **No regulatory regime** (GDPR/HIPAA/PCI) applies; no secrets, no logging of sensitive data.
- **Change-management traceability:** requirement → #18 → PR → new test → ratchet verdict kept intact (`workflow-issue-tracking`).

## 8. Assumptions, risks & open questions
- **Assumption:** the #18 ratchet records a per-module line-coverage baseline for `src/cdb_index.c` that the gate compares against. *(Confirm the exact baseline/threshold before "done.")*
- **Assumption:** existing harness primitives (`cdb_faultdev`, arenas, `cdb_index_work`) suffice to craft corrupt pages and force splits without new infrastructure — supported by `tests/test_index.c`.
- **Risk (testability seam):** some branches (e.g. a specific `CDB_E_OVERFLOW` on `CDB_INDEX_MAX_SPLIT`, or a `heap_add` `CDB_E_BUFFER_TOO_SMALL`) may be unreachable without a seam. *Mitigation:* if a path is genuinely unreachable via public API + crafted pages, document it as an accepted coverage gap rather than changing `src/` behavior; a seam is a last resort and must be flagged (AC13).
- **Risk:** reaching 100% exactly may be blocked by defensive/unreachable branches — **target is "toward 100%," ratchet-up, not a hard 100%** (AC12).
- **Open question (decide before design):** Is any `src/` testability/UB seam pre-authorized, or must the change be strictly test-only? Default assumed: **test-only**; a seam requires explicit approval.
- **Open question:** exact module coverage target/threshold the #18 gate enforces for `src/cdb_index.c` (needed to confirm AC12 PASS condition).