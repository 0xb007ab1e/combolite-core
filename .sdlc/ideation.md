# Requirements Spec — cdb_codec.c Coverage Ratchet (combolite-core #18)

## 1. Problem & business outcome
`src/cdb_codec.c` (LZMA2 compression codec, spec 15) is a trust boundary: it decompresses attacker-controllable streams. Its error/edge/branch paths are under-covered by the current suite (only the F4 dictionary-bound security path is directly exercised by `tests/test_cdb_codec_dict.c`). Uncovered negative paths are untested failure handling — latent correctness/security risk.

**Outcome (measurable):** C **line** coverage of `src/cdb_codec.c` rises toward 100% via new hermetic Unity tests, and the #18 coverage ratchet for this file advances with **no regression** on any other file. Success metric = post-merge line-coverage % for `src/cdb_codec.c` strictly greater than the pre-change baseline, ratchet floor raised accordingly.

## 2. Scope & non-goals
**In scope:** targeted Unity unit tests added in **one new file** `tests/test_cdb_codec_ratchet.c`, registered by **one** `cdb_add_test(...)` line; negative/abuse-path and edge-path coverage of the public `cdb_codec_*` API.

**Non-goals / out of scope:**
- **No `src/` behavior change.** The only exception is a genuine testability/UB seam that a path provably cannot be reached without — such a seam must be explicitly called out, justified, and treated as a **gated** change requiring human approval (it is not pre-authorized by this spec).
- No edits to `tests/CMakeLists.txt` beyond the single `cdb_add_test` line(s).
- No new dependencies, no network, no coverage-driving of unreachable branches by contrivance.
- Not chasing **branch**/MC/DC to 100% — target is line coverage toward 100%; genuinely-unreachable lines are documented, not forced.
- No changes to other test files.

## 3. Stakeholders & users
- **Consumers:** combolite-core maintainers; the #18 ratchet gate.
- **Sign-off:** repo owner (johnannis@fablabfortsmith.org) / SSDLC gate; architect + engineer refine site/test names downstream.

## 4. Functional requirements
- **FR1 — Registration & isolation.** Add `tests/test_cdb_codec_ratchet.c`; register with a single `cdb_add_test(test_cdb_codec_ratchet)` line; no other CMake changes.
- **FR2 — `cdb_codec_length` paths.** Cover NULL input, undecodable/truncated varint, and valid header.
- **FR3 — `cdb_codec_compress` paths.** Cover unsupported-codec, each invalid-arg guard, buffer-too-small (both the header-cap guard and the encoder `LZMA_BUF_ERROR`), and a success/edge (incl. zero-length) case.
- **FR4 — `cdb_codec_decompress` paths.** Cover unsupported-codec, invalid-arg guards, corrupt-stream guards (bad varint, truncated/short stream), and buffer-too-small (`plain > cap`, with `*out_len` set).
- **FR5 — Pure helpers.** Cover `cdb_codec_available`, `cdb_codec_worth_trying`, `cdb_codec_keeps`, `cdb_codec_bound`, `cdb_codec_work_size` across their true/false/zero branches.
- **FR6 — Build-variant safety.** Tests compile and pass both with `CDB_WITH_XZ` defined and undefined (the no-codec stubs return `CDB_E_UNSUPPORTED`/0).
- **FR7 — Gate-friendly hermetic style.** Every local initialized at declaration; every pointer guarded before deref; for NULL/negative paths pass NULL/bad args then ASSERT the returned status; synthetic fixtures only; existing file style.
- **FR8 — No production behavior change** (per §2 exception rule).

## 5. Acceptance criteria (pass/fail oracle per requirement)
> For behavioral ACs, `sites:` names the coverage-target function whose uncovered lines the new test must exercise; `tests:` names the intended new test (ctest id `combolite-core:test_cdb_codec_ratchet`, Unity `RUN_TEST` function). Names are best-intent; architect/engineer refine.

AC1: `tests/test_cdb_codec_ratchet.c` exists and is registered by exactly one new `cdb_add_test` line in `tests/CMakeLists.txt`; no other line in that file is modified. *(non-behavioral: structural diff check.)*

AC2: Line coverage of `src/cdb_codec.c` after the change is strictly greater than the recorded baseline, and no other file's coverage regresses below its ratchet floor (#18). *(non-behavioral: coverage-delta oracle.)*

AC3: `cdb_codec_length(NULL, n, &p)` and a truncated/undecodable varint input both return `CDB_E_CORRUPT`; a valid header returns `CDB_OK` with `*plain` equal to the encoded length.
    sites: cdb_codec_length
    tests: tests/test_cdb_codec_ratchet.c::test_length_null_corrupt_and_valid

AC4: `cdb_codec_compress` returns `CDB_E_UNSUPPORTED` for a non-LZMA2 codec, and `CDB_E_INVALID_ARG` for each of (`in==NULL && len>0`), `out==NULL`, `mem==NULL`.
    sites: cdb_codec_compress
    tests: tests/test_cdb_codec_ratchet.c::test_compress_rejects_bad_args

AC5: `cdb_codec_compress` returns `CDB_E_BUFFER_TOO_SMALL` when `cap < CDB_VARINT_MAX_LEN+1`, and also when `cap` holds the header but not the encoded stream (encoder buffer exhaustion).
    sites: cdb_codec_compress
    tests: tests/test_cdb_codec_ratchet.c::test_compress_buffer_too_small

AC6: A zero-length input (`len==0`) compresses to a valid form that decompresses back to zero bytes with `CDB_OK`; a normal buffer round-trips byte-exact. *(Skipped/asserts `CDB_E_UNSUPPORTED` when `CDB_WITH_XZ` is undefined.)*
    sites: cdb_codec_compress, cdb_codec_decompress
    tests: tests/test_cdb_codec_ratchet.c::test_compress_roundtrip_edges

AC7: `cdb_codec_decompress` returns `CDB_E_UNSUPPORTED` for a non-LZMA2 codec and `CDB_E_INVALID_ARG` for `in==NULL` or `mem==NULL`.
    sites: cdb_codec_decompress
    tests: tests/test_cdb_codec_ratchet.c::test_decompress_rejects_bad_args

AC8: `cdb_codec_decompress` returns `CDB_E_CORRUPT` for a bad/short varint header and for a truncated/short LZMA2 stream (length or end-position mismatch).
    sites: cdb_codec_decompress
    tests: tests/test_cdb_codec_ratchet.c::test_decompress_corrupt_streams

AC9: `cdb_codec_decompress` with `plain > cap` returns `CDB_E_BUFFER_TOO_SMALL` and sets `*out_len` to the stated plain length.
    sites: cdb_codec_decompress
    tests: tests/test_cdb_codec_ratchet.c::test_decompress_buffer_too_small_sets_outlen

AC10: `cdb_codec_available` returns true for `CDB_CODEC_NONE` unconditionally, build-dependent for `CDB_CODEC_LZMA2`, and false for a reserved codec id; `cdb_codec_worth_trying` is true when `always!=0` regardless of size, true when `len > page_size/4`, false otherwise; `cdb_codec_keeps` is true when `packed` saves ≥1/8 and false otherwise.
    sites: cdb_codec_available, cdb_codec_worth_trying, cdb_codec_keeps
    tests: tests/test_cdb_codec_ratchet.c::test_policy_helpers

AC11: `cdb_codec_bound(len) >= len` for representative lengths; `cdb_codec_work_size(CDB_CODEC_LZMA2, n) > 0` when `CDB_WITH_XZ` is defined and `== 0` for a non-LZMA2 codec (and `==0` in the no-codec build).
    sites: cdb_codec_bound, cdb_codec_work_size
    tests: tests/test_cdb_codec_ratchet.c::test_bound_and_work_size

AC12: Under `CDB_WITH_XZ`, an `LZMA_MEM_ERROR` path (no env allocator + undersized `work`) yields `CDB_E_BUFFER_TOO_SMALL` from compress and/or decompress. *(If this path is not reachable without a src seam, the AC is satisfied by documenting it as out-of-reach per §2 rather than forcing it.)*
    sites: cdb_codec_compress, cdb_codec_decompress
    tests: tests/test_cdb_codec_ratchet.c::test_work_memory_exhaustion_too_small

AC13: The suite passes (and the file builds) in both `CDB_WITH_XZ`-defined and -undefined configurations; the no-codec stubs are asserted to return `CDB_E_UNSUPPORTED`/0. *(non-behavioral: build-matrix oracle.)*

AC14: No non-comment change to any `src/` file is present in the diff; any proposed testability/UB seam is listed explicitly in the PR as a gated exception with justification. *(non-behavioral: diff/process check.)*

## 6. Data classification
- **Test fixtures:** synthetic, hand-built byte buffers → **public**. No production data, no PII/PHI/cardholder data enters the tests (master §5; `std-privacy` minimization satisfied by construction).
- **Code under test at runtime:** `cdb_codec` processes arbitrary page/column payloads which, in a live DB, may be **confidential/restricted**. This task introduces no new data handling and no logging of payloads; classification is unchanged. No real data is copied into tests (master §5 non-prod rule).

## 7. Security, privacy & compliance requirements
- **Trust boundary (flag for design/threat-model):** `cdb_codec_decompress` consumes untrusted compressed input — decompression-bomb / allocator-exhaustion (CWE-789/409, GHSA-rf29-8939-p85v) already mitigated by the F4 dictionary bound. This ratchet must **preserve** that behavior and **add** negative/abuse-path coverage (corrupt headers, oversized plain length, truncated streams) — it must not weaken any guard.
- **Abuse/misuse cases → tests (required):** every invalid-arg, corrupt-stream, unsupported-codec, and buffer-too-small path is asserted with its exact typed status (AC3–AC9, AC12). No path may silently succeed.
- **Fail-closed:** NULL/negative inputs must return a typed error, never deref/UB — verified by passing NULL then asserting status (FR7, AC3/AC4/AC7).
- **No new attack surface; no secrets; no network.** Hermetic, deterministic tests (master §4). 
- **Compliance:** none specific (internal library). Evidence chain requirement→issue #18→PR→test→gate verdict retained (`workflow-issue-tracking`).

## 8. Assumptions, risks & open questions
- **ASSUMPTION:** 64-bit `size_t`, so `v > SIZE_MAX` / `plain > SIZE_MAX` varint overflow branches in `cdb_codec_length`/`decompress` are effectively unreachable without a 32-bit build. *(Risk: those specific lines may stay uncovered — acceptable; document, do not contrive.)*
- **RISK (likely-unreachable via public API):** the `mem_alloc` overflow guard (`nmemb > SIZE_MAX/size`) and the `mem_free` NULL-ptr branch are internal to the liblzma allocator callbacks and may not be drivable from the public API. **OPEN QUESTION:** accept as documented-uncoverable, or is a testability seam warranted? A seam is a **gated src change** — decision needed before the engineer forces coverage here.
- **RISK:** reliably triggering `LZMA_MEM_ERROR` (AC12) via an undersized `work` buffer is liblzma-version-dependent. If brittle, prefer the documented-out-of-reach route over a flaky test (flaky tests are defects, master §4).
- **ASSUMPTION:** `CDB_VARINT_MAX_LEN` and the `cdb_status` enum values referenced are stable public API from `cdb_varint.h`/`cdb_common.h`.
- **OPEN QUESTION:** confirm the #18 ratchet measures **line** coverage specifically (idea says line) so AC2's oracle targets the right metric.