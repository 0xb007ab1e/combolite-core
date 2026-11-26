Design complete. Analyzed `src/cdb_index.c` (B+tree over pager), existing `tests/test_index.c` harness, `cdb_add_test` registration, pager/overflow APIs, and the #18 ratchet config. This is a **test-only** brownfield slice — one new Unity file + one CMake registration line.

---

# Design — `cdb_index.c` Coverage Ratchet (#18)

## 1. Context & constraints
- **Goal:** raise measured C **line** coverage of `src/cdb_index.c` toward 100% by exercising remaining error/edge/branch paths, under the #18 ratchet (floor moves up, never regresses).
- **Hard constraints (from ideation):** no `src/` behavior change (default); `tests/CMakeLists.txt` touched only to add the `cdb_add_test` line; one new hermetic file `tests/test_cdb_index_ratchet.c`; existing style; gate-hygiene coding rules.
- **Approach:** single test translation unit. All uncovered paths are reachable via the **public API + crafted/corrupt pages** using only existing harness primitives (`cdb_faultdev`, static arenas, `cdb_index_work`, `cdb_pager_read`/`cdb_pager_write`). No new infrastructure, no seam.

## 2. Components
| Component | Role |
|---|---|
| `tests/test_cdb_index_ratchet.c` | New Unity test TU. Owns the setUp/tearDown scaffold (in-memory faultdev + arenas, mirroring `test_index.c`), the corrupt-page crafting helpers, the 10 behavioral test functions, and `main` (Unity runner). |
| `tests/CMakeLists.txt` (1 line) | `cdb_add_test(test_cdb_index_ratchet)` — registers ctest `combolite-core:test_cdb_index_ratchet`. |
| `.jev/coverage.toml` (gate-side) | Repo-wide `line_min` floor. **Not edited by this slice** — see ADR-5 / gate request. |

## 3. Interfaces (test → system under test)
Public API only (`cdb_index.h`): `cdb_index_create/open/put/get/delete/drop`, `cdb_index_seek/next`, sizing helpers, and the internal hook `cdb_index_common_prefix_for_test`. Corrupt-page injection goes through `cdb_pager_read` → mutate payload → `cdb_pager_write` (reseals checksum, so the page passes CRC but fails the logical `view_node`/`view_entry` invariants → `CDB_E_CORRUPT`).

Internal test helpers (static, in the new TU):
- `craft_node(level, flags, count, prefix_len, heap_off, ...)` → writes a minimal node payload to a lid so decode invariants can be violated one field at a time.
- `corrupt_root_field(off, byte)` / `point_child_to(lid, target)` → targeted mutation of a live node page.
- Small `put_id`/`has_id`/`scan` style helpers (reused pattern from `test_index.c`).

## 4. Data flows
1. **Validation path:** test passes NULL/negative/oversized args → `cdb_index_put`/`setup` early-return → ASSERT `CDB_E_INVALID_ARG`.
2. **Corrupt-decode path:** craft/mutate page bytes → public read (`get`/`open`/`seek`+`next`/`drop`) → `read_node`→`view_node`→`view_entry` → ASSERT `CDB_E_CORRUPT`, clean under ASan/UBSan (no OOB).
3. **Structural path:** bulk `put` forces leaf split → `write_node`→`split_root`→`propagate`; bulk `delete` empties nodes → `collapse_root`. ASSERT keys retrievable before / absent after.
4. **Overflow path:** values > inline limit → `in_chain`/`cdb_overflow_*` call sites via put/get/next/delete/drop.
5. **Hook path:** direct `cdb_index_common_prefix_for_test` incl. `b==0` guard (#17 regression, no pointer-overflow UB).

## 5. Trust boundary & STRIDE
**Boundary:** on-disk index-node page bytes → in-memory parser (`view_node`, `view_entry`, `read_node`, `expand`, `descend`). Untrusted input per master §9; data classification *internal*, bytes treated *untrusted* in tests.

| STRIDE | Threat at boundary | Control proven by tests |
|---|---|---|
| **T** Tampering | Mutated page (bad level/prefix/heap bounds, bad slot offset, malformed varint, truncated value/child, wrong-type/missing child) | `view_node`/`view_entry`/`read_node` **fail closed** → `CDB_E_CORRUPT`, never a successful parse (AC4–AC6, AC10) |
| **I** Info disclosure | Out-of-bounds read from crafted offsets/lengths | Every length checked vs payload end; AC4/AC11 assert sanitizer-clean (no OOB, no `b==0` pointer-overflow UB) |
| **D** DoS | Over-deep tree / cycle | `CDB_INDEX_MAX_DEPTH` guard in `descend`/`get`/`drop_subtree` → `CDB_E_CORRUPT` (AC6, AC10) |
| **E** EoP | — | Pure in-memory parser, no privilege transition; out of scope |
| S / R | — | N/A (no identity/audit at this layer) |

Tests prove the fail-closed contract; they do **not** replace a full parser threat model (flagged for #18 follow-up, per ideation §7).

## 6. Key decisions (ADRs)
- **ADR-1 — Single test TU, no per-function file split.** All AC `sites:` (test functions) live in one `.c`; disjoint-path decomposition is impossible within one file, and the functions share scaffold/helpers. One module = one engineer slice. *(SRP honored at function level, not file level.)*
- **ADR-2 — Strictly test-only; defensive-branch gaps accepted over a seam.** Default from ideation §8: no `src/` edit. Any branch genuinely unreachable via public API + crafted pages (e.g. a `heap_add` `BUFFER_TOO_SMALL`, `CDB_E_OVERFLOW` on `MAX_SPLIT`) is documented as an **accepted coverage gap**, not forced by a source seam. A seam would be a flagged deviation requiring approval (AC13) — none planned.
- **ADR-3 — Corrupt pages via `pager_write` reseal, not raw buffer pokes.** Mutate payload then write through the pager so CRC passes and the *logical* invariant is what fails — this exercises the real decode path and stays hermetic (no checksum-bypass hacks). Reuses existing primitives (AC14).
- **ADR-4 — Reuse `test_index.c` scaffold verbatim in style** (faultdev + static arenas, `setUp`/`tearDown`), satisfying hermeticity and "existing style." No shared mutable state across tests; deterministic on repeat runs.
- **ADR-5 — Ratchet floor is gate-managed; `.jev/coverage.toml` not edited by this slice.** `line_min` is a repo-wide floor (currently 50); raising it could break unrelated modules and is a CI-config change (non-goal). AC12's oracle is the measured per-module delta; whether the gate needs a manual baseline bump is an **open question / gate request** surfaced to the coordinator (ideation §8).
- **ADR-6 — Gate-hygiene coding contract (AC15):** every local initialized at declaration; every pointer guarded before deref; NULL/negative paths pass NULL/invalid then ASSERT the returned status (never deref the output on an error path).

## 7. Site ↔ AC traceability (names locked to ideation `sites:`)
`main`→AC1 · `test_put_invalid_args`→AC2 · `test_setup_open_invalid`→AC3 · `test_corrupt_view_node`→AC4 · `test_corrupt_view_entry`→AC5 · `test_corrupt_read_node_descend`→AC6 · `test_overflow_values`→AC7 · `test_split_and_collapse`→AC8 · `test_get_cursor_edges`→AC9 · `test_drop_paths`→AC10 · `test_common_prefix_hook`→AC11. (ctest id: `combolite-core:test_cdb_index_ratchet`; ideation label `ctest::test_cdb_index_ratchet`.)

## 8. Module manifest

```json
{"modules": [
  {"name": "cdb_index_ratchet_tests", "paths": ["tests/test_cdb_index_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity TU raising src/cdb_index.c line coverage: validation, corrupt-page decode (view_node/view_entry/read_node/expand/descend), overflow-chain, split/root-growth/propagate/collapse, get/cursor edges, drop paths, and the common_prefix #17 hook; sites main,test_put_invalid_args,test_setup_open_invalid,test_corrupt_view_node,test_corrupt_view_entry,test_corrupt_read_node_descend,test_overflow_values,test_split_and_collapse,test_get_cursor_edges,test_drop_paths,test_common_prefix_hook. Owns setUp/tearDown faultdev+arena scaffold and craft_node/corrupt-page helpers. CMakeLists edit = the single added cdb_add_test(test_cdb_index_ratchet) line only.", "depends_on": []}
]}
```

---

## Summary for coordinator
- **Built (design):** architecture + STRIDE + 6 ADRs for a test-only coverage slice; persisted nothing to `src/`. One module, one engineer slice.
- **Paths:** `tests/test_cdb_index_ratchet.c` (new), `tests/CMakeLists.txt` (+1 `cdb_add_test` line).
- **Decisions:** strictly test-only (no seam); corrupt-page via pager reseal; defensive-branch gaps accepted over source edits; gate-hygiene contract enforced.
- **Test/gate status:** not yet implemented (design phase). No src behavior change → AC13 holds by construction.
- **Gate requests / open questions (surface to human):**
  1. Does the #18 gate need a **manual baseline bump** in `.jev/coverage.toml`, or is the per-module high-water mark gate-recorded? (ideation §8 — confirm before "done"; `.jev/coverage.toml` deliberately left out of the module to avoid a repo-wide floor break.)
  2. Confirm the exact per-module coverage target/threshold for `src/cdb_index.c` so AC12 PASS condition is unambiguous.
- **No gated action pending** (no commit/push/deploy in design phase). **No further delegation needed** — single slice.