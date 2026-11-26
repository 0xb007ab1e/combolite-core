Analysis complete. I've read the full `cdb_coord.c` (1814 lines), the public API (`cdb_coord.h`), the hermetic test env (`cdb_faultenv`), the existing coord test patterns, and `tests/CMakeLists.txt`. Here is the design.

---

# Design — `cdb_coord.c` coverage-ratchet increment (#18)

## 1. Context & shape of the work

Brownfield, **test-only**. Deliverable: raise measured C line coverage of `src/cdb_coord.c` toward 100% by adding targeted Unity unit/negative tests in **one new hermetic translation unit** registered with **one** `cdb_add_test` line. Zero production-behavior change (seam only if a genuine UB/testability need is proven, under AC9). The authoritative oracle is the ratchet delta (>0) for this one file; per-path ACs name likely uncovered clusters.

The uncovered surface splits cleanly into three reachability classes, which drives the test fixtures (not separate build modules — see ADR-0001):

- **Pure codec** (no env): `cdb_coord_encode`, `cdb_coord_decode`, `zero` (static, reached via decode), `cdb_coord_beats` — all exercisable from hand-built byte buffers. Highest-density coverage win (every decode reject branch + the reserved-region `zero()` loop).
- **Degraded clock/capability** (stub env, no real I/O): `mono_now`/`wall_now`/`cdb_coord_clock` NULL-hook fallbacks, `scan`'s `list==NULL`, `settle_liveness`'s `!have_mono` early-out — reached via `cdb_coord_clock` (direct) and the state-guard wrappers.
- **Joined single-coordinator** (hermetic `cdb_faultenv`, `live_others==0`): `CDB_E_STATE` not-joined guards on every `*_body`, `CDB_E_OVERFLOW` (`claim_block` at `CDB_COORD_MAX_BLOCKS`), `remove_slot` without `holding_all`/out-of-range, `read_slot` missing/foreign-db file.

## 2. Components / interfaces (test-side)

Single TU `tests/test_cdb_coord_ratchet.c`, standard Unity `setUp`/`tearDown`/`RUN_TEST`/`main`. Test functions keep the exact names the ideation `tests:` sub-lines declare (named-site traceability for the behavioral gate):

| Test fn | AC | Interfaces exercised (public entry → body/site) |
|---|---|---|
| `test_decode_rejects_malformed` | AC2 | `cdb_coord_decode` → `zero` (bad magic/order/CRC→`CDB_E_CORRUPT`; epoch→`CDB_E_UNSUPPORTED`; role/flag/req_kind/nblocks/reserved→`CDB_E_MALFORMED`) |
| `test_encode_decode_roundtrip` | AC3 | `cdb_coord_encode`→`cdb_coord_decode` full record incl. `nblocks` blocks, field-by-field |
| `test_beats_ordering` | AC3 | `cdb_coord_beats` across `req_time`→`priority`→`session` tiebreak incl. equal-operands false case |
| `test_degraded_env_paths` | AC4 | `cdb_coord_clock`→`mono_now`/`wall_now` (NULL mono→now→0); join/beat on stub env→`scan` `list==NULL`, `settle_liveness` `!have_mono` |
| `test_state_and_overflow_guards` | AC5 | un-joined wrappers → `beat_body`/`baton_try_body`/`reserve_tx_body`/`set_journal_body`/`publish_pin_body`→`CDB_E_STATE`; joined `claim_block_body`@MAX_BLOCKS→`CDB_E_OVERFLOW`; `remove_slot_body` no-`holding_all`/oob→`CDB_E_STATE` |
| `test_abuse_null_and_bounds` | AC6 | `cdb_coord_decode` all-zero/boundary buffer (typed reject); `cdb_coord_read_slot`→`read_file` missing & foreign-`db_id` file → `valid==0` |

Note on AC5 `sites`: the named sites (`beat_body`, `claim_block_body`, …) are **static**; tests reach them through their public wrappers (`cdb_coord_beat`, `cdb_coord_claim_block`, …) — same guarded line, no src change. This mapping is the intended, consistent reading of the spec's site names.

**Fixtures (test-internal, no new support TU):**
- `make_valid_header(rec, order, h[CDB_COORD_HALF])` — encode a known-good record for targeted single-byte corruption.
- `setup_stub_env(ops_subset)` — a static `cdb_env_ops` vtable in the test with selectively-NULL `mono`/`now`/`list`/`lock_open` to drive degraded branches with no real I/O.
- `setup_joined(fe, c)` — `cdb_faultenv_init` → `cdb_coord_join` a lone coordinator (`live_others==0`) for the overflow/state/read_slot cases, matching existing `test_coord*` usage.

## 3. Data flows

1. **Codec**: test builds `cdb_coord_rec` → `cdb_coord_encode` → `uint8_t[CDB_COORD_HALF]` → optional single-byte corruption → `cdb_coord_decode` → `TEST_ASSERT` on `cdb_status` + every decoded field.
2. **Degraded**: static stub `cdb_env_ops` (NULL subsets) + hand-built `cdb_coord` → `cdb_coord_clock` / un-joined guard wrappers → `TEST_ASSERT` on returned value/status; no deref UB.
3. **Joined**: `cdb_faultenv` arena → `cdb_coord_join` → mutate `c->me.nblocks` / `holding_all` / slot index → `cdb_coord_claim_block`/`remove_slot`/`read_slot` → `TEST_ASSERT` status / `valid`.

## 4. Trust boundary — STRIDE (existing boundary, test is the proof)

Only one relevant boundary, and it is **pre-existing** (no new runtime surface, tests only): **on-disk coordinator bytes → `cdb_coord_decode`/`read_file`** — bytes authored by another process or a corrupt/hostile actor.

- **S**poofing — forged `session`/`db_id` in a slot file → rejected by `read_file`'s `db_id` compare (`valid=0`). Covered by `test_abuse_null_and_bounds` (foreign-db file).
- **T**ampering — bad magic / wrong order byte / bad CRC32C → `CDB_E_CORRUPT`. Covered by `test_decode_rejects_malformed`.
- **R**epudiation — n/a (no audit path here).
- **I**nformation disclosure / over-read — out-of-range `nblocks` or non-zero reserved regions would drive a block-array over-read (CWE-125); the decoder bounds `nblocks ≤ CDB_COORD_MAX_BLOCKS` and the `zero()` guards on `[153,160)`, `[160+16·nblocks,496)`, `[504,508)` fail-close to `CDB_E_MALFORMED`. These are the exact lines the new tests target.
- **D**enial of service — malformed length/count can't force unbounded work (fixed 512-byte half); asserted via the malformed-reject set.
- **E**levation of privilege — n/a (no authz in coordinator decode).

These tests are the fail-closed **proof** for CWE-20 (improper input validation) and CWE-125 (over-read) at this boundary — the master §4 / `@rules/topic-testing.md` adversarial-path mandate. Every abuse assertion checks the **typed status**, never crash-free-run alone (AC6).

## 5. Key ADRs

- **ADR-0001 — One test TU + one `cdb_add_test` line (no split).** The three reachability classes live as `setUp`-separated test functions in a single file, not separate files. Rationale: every new test file would also edit the shared `tests/CMakeLists.txt`, and parallel engineers editing that shared file violates parallel-edit atomicity (master §1); the ideation also mandates one file + minimal CMake churn (AC8). One slice, one owner. No target-name collision with the duplicated `#18` block (new name `test_cdb_coord_ratchet`).
- **ADR-0002 — Zero production-source change.** Reach static internals only through public wrappers + direct calls to public `cdb_coord_encode/decode/beats/clock/read_slot`. If a residual line is genuinely unreachable without a seam, surface it under AC9 (minimal, behavior-preserving, red→green-justified, flagged security-relevant) — **default: no `src/` diff** (`git diff --stat src/` empty).
- **ADR-0003 — Two hermetic fixtures, no new support code.** Pure byte-buffer path for codec; `cdb_faultenv` + a test-local stub `cdb_env_ops` vtable for degraded/joined paths. No wall-clock timing, no network, no outside-tree filesystem; deterministic + order-independent (AC7: green ≥2× and under `CDB_SANITIZE`).
- **ADR-0004 — Fail-closed, gate-friction-free style.** Every abuse/negative test asserts the returned `cdb_status`/output (typed rejection). Every local initialized at declaration; every pointer guarded before deref (FR5) — satisfies the sanitizer/warning build and avoids UB flags.
- **ADR-0005 — Coverage oracle = ratchet delta.** Target gcov-identified uncovered lines of `src/cdb_coord.c`; delta>0 with no previously-covered line regressing (AC1). Reaching *toward* 100%; genuinely-unreachable defensive lines are absorbed, not forced.

## 6. Test / gate status (planned)
Local gates before any gated action: full `ctest` all-green (AC10), `${CDB_WARNINGS}` clean, `CDB_SANITIZE` build no leak/UB (AC7), ratchet reports non-regression + positive per-file delta (AC1/FR7), `git diff` shows `src/` empty and `tests/CMakeLists.txt` additions-only (AC8/AC9). Commit/PR body cites #18 (AC11).

## 7. Gate requests awaiting human approval
None yet — design phase. Commit/push/PR remain gated (`@rules/workflow-gated-actions.md`); the implementation slice stops before any VCS write and returns a gate request. No further-delegation needs (single small slice).

## MODULE MANIFEST

```json
{"modules": [
  {"name": "coord_ratchet_tests", "paths": ["tests/test_cdb_coord_ratchet.c", "tests/CMakeLists.txt"], "purpose": "One hermetic Unity TU + its single cdb_add_test registration line raising src/cdb_coord.c line coverage (#18). Test fns: test_decode_rejects_malformed (AC2: cdb_coord_decode/zero reject branches), test_encode_decode_roundtrip (AC3: cdb_coord_encode->cdb_coord_decode full record), test_beats_ordering (AC3: cdb_coord_beats tiebreak chain), test_degraded_env_paths (AC4: cdb_coord_clock/mono_now/wall_now/scan list==NULL/settle_liveness via stub cdb_env_ops), test_state_and_overflow_guards (AC5: un-joined wrappers->CDB_E_STATE, claim_block@CDB_COORD_MAX_BLOCKS->CDB_E_OVERFLOW, remove_slot no-holding_all/oob->CDB_E_STATE), test_abuse_null_and_bounds (AC6: decode boundary reject + read_slot/read_file missing & foreign-db_id valid==0). Fail-closed typed-status asserts; locals init at decl; pointers guarded; cdb_faultenv + stub-vtable hermetic; no src/ change (AC9 default empty); CMakeLists diff additions-only (AC8).", "depends_on": []}
]}
```

Single module: the work is one indivisible test TU plus its one-line registration in the shared `tests/CMakeLists.txt` — splitting across engineers would collide on that shared file (atomicity). The internal test-function decomposition above is the implementation structure within the slice.