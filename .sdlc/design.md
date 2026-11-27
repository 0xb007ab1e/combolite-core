Complete picture. Key confirmation: `.jev/coverage.toml` sets `line_min = 50` — the #18 ratchet measures **line coverage** (resolves spec §8 open question Q). No src change needed; all target paths reachable via the public API.

---

# Design — cdb_codec.c Coverage Ratchet (combolite-core #18)

`dsp: 1.0.0 · step: architecture · artifact: test-coverage-increment · ref: #18 · src-change: none`

## 1. Summary & decision

Brownfield, **test-only** increment. One new hermetic Unity file `tests/test_cdb_codec_ratchet.c` + exactly one `cdb_add_test(test_cdb_codec_ratchet)` line in `tests/CMakeLists.txt`. **No `src/` behavior change** — every AC path is reachable through the public `cdb_codec_*` API without a seam. Both build variants (`CDB_WITH_XZ` on/off) compile and pass.

This is fundamentally **one cohesive engineer slice**: a single test translation unit plus its one registration line. Parallel-edit atomicity (master §1) forbids splitting one `.c` file across agents, so the manifest is one module. The AC groups below are *functions within that file*, not separable modules.

## 2. Uncovered-line analysis (the real coverage delta)

Existing suite (`test_codec.c` + `test_cdb_codec_dict.c`) already covers: success round-trips (incl. len 0/1), determinism, `codec!=LZMA2` on compress (ZSTD), encoder `LZMA_BUF_ERROR` (cap=20), compress `LZMA_MEM_ERROR` (work_size=1024), decompress `plain>cap` (cap=100), truncation/trailing/length-mismatch corrupt, dict-bound F4, thresholds, `cdb_codec_available`. The **genuinely uncovered** lines this file must newly exercise:

| Site (src fn) | Uncovered path | AC | Test fn |
|---|---|---|---|
| `cdb_codec_length` | `in==NULL` guard; varint-decode-fail guard | AC3 | `test_length_null_corrupt_and_valid` |
| `cdb_codec_compress` | `in==NULL && len>0`; `out==NULL`; `mem==NULL` invalid-arg guards | AC4 | `test_compress_rejects_bad_args` |
| `cdb_codec_compress` | header-cap guard `cap < CDB_VARINT_MAX_LEN+1` (=11); encoder `LZMA_BUF_ERROR` | AC5 | `test_compress_buffer_too_small` |
| `cdb_codec_compress`,`cdb_codec_decompress` | zero-length + normal round-trip (breadth; no-XZ → `CDB_E_UNSUPPORTED`) | AC6 | `test_compress_roundtrip_edges` |
| `cdb_codec_decompress` | `codec!=LZMA2` unsupported; `in==NULL`; `mem==NULL` guards | AC7 | `test_decompress_rejects_bad_args` |
| `cdb_codec_decompress` | bad/short varint header; truncated/short stream corrupt | AC8 | `test_decompress_corrupt_streams` |
| `cdb_codec_decompress` | `plain>cap` → `CDB_E_BUFFER_TOO_SMALL` with `*out_len` set | AC9 | `test_decompress_buffer_too_small_sets_outlen` |
| `cdb_codec_available`,`cdb_codec_worth_trying`,`cdb_codec_keeps` | true/false/zero branches, reserved id | AC10 | `test_policy_helpers` |
| `cdb_codec_bound`,`cdb_codec_work_size` | `>=len`; LZMA2 `>0` / non-LZMA2 `==0` / no-XZ `==0` | AC11 | `test_bound_and_work_size` |
| `cdb_codec_compress`,`cdb_codec_decompress` | `LZMA_MEM_ERROR` via undersized `work` (brittle) | AC12 | `test_work_memory_exhaustion_too_small` |

**Documented-uncoverable (do NOT contrive — spec §8):** `v > SIZE_MAX` / `plain > SIZE_MAX` varint-overflow branches (unreachable on 64-bit `size_t`); `mem_alloc` `nmemb > SIZE_MAX/size` overflow guard and `mem_free` NULL branch (internal liblzma allocator callbacks, not drivable from public API); `!filters_for` / `lzma_properties_encode != LZMA_OK` (preset-1 does not fail). These stay prose-documented in the test header, not forced. **Gated-exception trigger:** if the engineer finds a target line reachable ONLY via a src seam, STOP and return a gate request (spec §2 / `workflow-gated-actions`) — a seam is a human-approved src change, not pre-authorized.

## 3. Components & interfaces

- **Code under test (unchanged):** public API in `src/cdb_codec.h` — `cdb_codec_{available,work_size,bound,worth_trying,keeps,length,compress,decompress}`. Status enum from `combolite/cdb_common.h`; `CDB_VARINT_MAX_LEN` from `cdb_varint.h`.
- **Test harness (reused, not modified):** Unity (`third-party/unity`), `cdb_add_test` CMake fn, `combolite_testing` support lib. `setUp`/`tearDown`/`main` with `UNITY_BEGIN/END`, `RUN_TEST` under `#ifdef CDB_WITH_XZ`/`#else` split.
- **Fixtures (new, synthetic/public):** a `t_alloc`/`t_free` `cdb_env_ops` + `cdb_env` (style from `test_codec.c`); static `plain`/`packed`/`back` byte buffers; a `make_valid()` helper to build a real compressed form for corrupt-stream mutations. All hand-built bytes — no production data (master §5; data classification: public per §6).

## 4. Data flow

```
test fn → (synthetic bytes / NULL / bad-arg)
        → cdb_codec_* public call
        → TEST_ASSERT_EQUAL_INT(expected typed cdb_status, actual)
        → [success paths] TEST_ASSERT_EQUAL_MEMORY round-trip byte-exact
```
No I/O, no network, no clock, no shared mutable state across tests (each sets up its own `cdb_codec_mem`). Hermetic + deterministic (master §4; `topic-testing`). The AC12 work-exhaustion path is the only brittleness risk — if liblzma-version-dependent and flaky, engineer prefers the documented-out-of-reach route over a flaky test (flaky = defect, master §4).

## 5. Trust boundaries — STRIDE (scoped to this change)

`cdb_codec_decompress` is the live trust boundary: it consumes **attacker-controllable compressed input** (page/column payloads). This task does not cross a *new* boundary; it **adds negative/abuse-path coverage** of the existing one and must not weaken any guard (F4 dict-bound preserved).

| STRIDE | At the codec boundary | This change's role |
|---|---|---|
| **S** Spoofing | n/a (no identity) | — |
| **T** Tampering | corrupt/truncated stream, mutated varint/property byte | **adds** AC8 corrupt-header/short-stream tests asserting typed `CDB_E_CORRUPT` |
| **R** Repudiation | n/a (no logging of payloads; classification unchanged) | — |
| **I** Info disclosure | over-read on malformed length | `plain>cap`→`CDB_E_BUFFER_TOO_SMALL` (AC9) asserted, `*out_len` set, no over-read |
| **D** DoS | decompression-bomb / allocator exhaustion (CWE-789/409, GHSA-rf29-8939-p85v) | F4 dict-bound **preserved**; AC12 exercises `LZMA_MEM_ERROR` fail-closed to `CDB_E_BUFFER_TOO_SMALL` |
| **E** EoP | n/a | fail-closed NULL/bad-arg guards (AC3/4/7) asserted — never deref/UB |

Threat-model note: this is verification work *on* an already-threat-modeled boundary (spec 15 / F4), not a new boundary — no new `docs/security/threat-model.md` entry required; evidence chain requirement→#18→PR→test→gate retained (`workflow-issue-tracking`).

## 6. Key ADR decisions

- **ADR-1 — Test-only, zero src change.** All AC paths reachable via public API. Any seed of a seam is a gated src change, returned for approval, not taken autonomously. *(Consequence: a few internal lines stay documented-uncoverable; acceptable per spec §2/§8 — line coverage, not branch/line-100%, is the target.)*
- **ADR-2 — Ratchet metric = line coverage.** Confirmed from `.jev/coverage.toml` `line_min`; AC2 oracle targets line %. Resolves spec §8 open question Q.
- **ADR-3 — Single file, single `cdb_add_test` line.** Honors FR1 and parallel-edit atomicity; no other `tests/CMakeLists.txt` line touched (AC1 structural diff).
- **ADR-4 — Build-variant split via `#ifdef CDB_WITH_XZ`.** Mirrors existing `test_codec.c`/`test_cdb_codec_dict.c` structure; no-XZ branch asserts stubs return `CDB_E_UNSUPPORTED`/`0` (FR6/AC13).
- **ADR-5 — Gate-friendly style (FR7).** Every local initialized at declaration; every pointer guarded before deref; NULL/negative paths pass NULL/bad args then `ASSERT` the returned typed status; synthetic fixtures only; existing file style + `.clang-format`.
- **ADR-6 — Don't contrive unreachable lines.** 64-bit overflow branches and internal allocator-callback branches documented in the test header, not forced (avoids coverage theater; `topic-testing` "coverage is a floor, not the goal").

## 7. Definition of done (this slice)

Builds + passes both variants; `src/cdb_codec.c` line % strictly above baseline, no other file regresses below its #18 floor (AC2); exactly one `cdb_add_test` line added, no other `tests/CMakeLists.txt` change (AC1); diff contains no non-comment `src/` change (AC14); every abuse path asserts its exact typed status (no silent success, §7); hermetic/deterministic (master §4). Test name = ctest id `combolite-core:test_cdb_codec_ratchet`.

## 8. Further-delegation needs

None — single engineer slice. (If, during implementation, AC12 proves genuinely unreachable without a src testability seam, the engineer returns a **gate request** for the seam rather than forcing it — not a delegation, a human approval.)

---

## MODULE MANIFEST

```json
{"modules": [
  {"name": "test_cdb_codec_ratchet", "paths": ["tests/test_cdb_codec_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity test file raising src/cdb_codec.c line coverage toward 100% — covers cdb_codec_length NULL/corrupt/valid (test_length_null_corrupt_and_valid), cdb_codec_compress bad-arg guards (test_compress_rejects_bad_args), header-cap + encoder buffer-too-small (test_compress_buffer_too_small), zero-length/normal round-trip (test_compress_roundtrip_edges), cdb_codec_decompress unsupported/bad-arg guards (test_decompress_rejects_bad_args), corrupt-stream paths (test_decompress_corrupt_streams), plain>cap with out_len set (test_decompress_buffer_too_small_sets_outlen), policy helpers available/worth_trying/keeps (test_policy_helpers), bound + work_size branches (test_bound_and_work_size), and LZMA_MEM_ERROR work-exhaustion (test_work_memory_exhaustion_too_small); #ifdef CDB_WITH_XZ split with no-codec stubs asserting CDB_E_UNSUPPORTED/0. Registered by exactly one new cdb_add_test(test_cdb_codec_ratchet) line; no src/ behavior change.", "depends_on": []}
]}
```

**Note on the manifest:** this slice is deliberately one module. The ten `RUN_TEST` functions all live in one translation unit (`tests/test_cdb_codec_ratchet.c`); splitting them across engineers would make two agents edit the same file, violating parallel-edit atomicity (master §1). `tests/CMakeLists.txt` is shared repo-wide but this build touches it in exactly one additive line owned by this module, so paths stay disjoint. `sites:` names in the spec ACs already match the real `src/cdb_codec.c` function names; `tests:` names are preserved verbatim so the behavioral gate's named-site traceability lines up.