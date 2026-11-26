Grounded. Writing the spec.

---

# Requirements Spec — `cdb_colenc.c` Test-Coverage Ratchet Increment (refs #18)

## 1. Problem & business outcome
`src/cdb_colenc.c` (column-chunk encoder/decoder, combolite-core) has residual uncovered error/edge/branch lines below the #18 coverage-ratchet target. Untested branches on a module that **parses untrusted chunk bytes** (decoder trust boundary) are latent-defect and silent-regression risk.

**Outcome (measurable):** raise C **line coverage** of `src/cdb_colenc.c` toward **100%** and satisfy the #18 ratchet gate (coverage must not regress; meets/exceeds the recorded baseline for this file). Added tests include explicit negative/abuse-path assertions, hardening the decoder boundary. **No `src/` behavior change** unless a genuine testability/UB seam is required — and then it is surfaced, not silently made.

## 2. Scope & non-goals
**In scope**
- One NEW hermetic Unity test file (`tests/test_cdb_colenc_ratchet.c`) targeting remaining error/edge/branch paths of `cdb_colenc.c`.
- Register it via a single `cdb_add_test(test_cdb_colenc_ratchet)` line in `tests/CMakeLists.txt`.
- Explicit negative/abuse-path (NULL / bad-arg / truncated / out-of-range) tests.

**Non-goals / out of scope**
- NO `src/` behavior change. A testability/UB seam is permitted **only** if a path is otherwise unreachable through the public API; it must be explicitly called out (see Open Questions) — treat as a flag to the architect, not an in-scope change here.
- NO edits to `tests/CMakeLists.txt` beyond the single `cdb_add_test` line.
- NO changes to `tests/test_colenc.c` or other existing tests; no re-coverage of already-covered paths for their own sake.
- No new encodings, API, perf, or format changes.
- Provably-unreachable arithmetic-overflow guards (absurd `n`, e.g. `packed_bytes`/`dict_table_words` overflow branches) are **not** force-covered; list them as justified residual (Assumptions).

## 3. Stakeholders & users
- **Owner / author:** john.annis@fablabfortsmith.org.
- **Consumers:** combolite-core maintainers; the #18 coverage-ratchet gate; downstream readers relying on decoder robustness.
- **Sign-off:** combolite-core maintainer via the standard PR review + green gates (coverage ratchet, build, tests).

## 4. Functional requirements
Each targets currently-uncovered paths reachable through the **public** `cdb_colenc.*` API with hermetic, in-process inputs, matching existing `test_colenc.c` style (locals initialized at declaration; pointers guarded before deref; NULL/negative paths pass NULL then assert the returned status).

- **FR1 — Encoder argument-guard branches.** Exercise the un-hit `CDB_E_INVALID_ARG` guards in `encode_impl` (via `cdb_colenc_encode` / `cdb_colenc_encode_as`): `out_len == NULL`; `n>0 && values == NULL`; `n>0 && scratch == NULL`; `out == NULL && out_cap > 0`; forced `want > CDB_COLENC_BITPACK`; `n==0 && values_len != 0`.
- **FR2 — Reader-init argument guards.** Exercise `cdb_colenc_reader_init` guards: `r == NULL`; `data == NULL && len > 0`; invalid tag rejected by `normalize_tag`.
- **FR3 — `parse_item` NULL-pointer guard (#23/F5c abuse path).** Reach the `p == NULL` guard through the public reader (`data == NULL, len == 0, n > 0`, plain) and assert the typed `CDB_E_INVALID_ARG` fail-closed status.
- **FR4 — Reader lifecycle error paths.** `cdb_colenc_reader_finish` after a partial read (`i != n`) → `CDB_E_STATE`; `cdb_colenc_next` returning a **sticky** prior error unchanged.
- **FR5 — `init_bitpack` truncation/edge branches.** Cover timestamp `len < 1` → `CDB_E_TRUNCATED`; post-min-varint `pos >= len` → `CDB_E_TRUNCATED`; min-varint decode failure propagation — on bit-packed reads via `cdb_colenc_validate` / reader init.
- **FR6 — Residual branch sweep.** Cover any branch in `cdb_colenc.c` still unexecuted after FR1–FR5 (e.g. dictionary first-use ordering boundaries, `build_dict` early-stop, run/sink edges) needed to reach the ratchet target, named concretely once gcov identifies them.
- **FR7 — Registration & hermeticity.** New file registered via exactly one `cdb_add_test` line; tests deterministic and hermetic (no network, wall-clock, filesystem, or shared mutable state across cases).

## 5. Acceptance criteria
AC1: Running `cdb_colenc_encode`/`cdb_colenc_encode_as` with each FR1 bad-argument combination returns `CDB_E_INVALID_ARG` (asserted per case), with NULL passed where the guard expects it.
    sites: test_encode_arg_guards
    tests: tests/test_cdb_colenc_ratchet.c::test_encode_arg_guards

AC2: `cdb_colenc_reader_init` returns `CDB_E_INVALID_ARG` for each FR2 case (`r==NULL`, `data==NULL && len>0`, invalid tag).
    sites: test_reader_init_arg_guards
    tests: tests/test_cdb_colenc_ratchet.c::test_reader_init_arg_guards

AC3: A reader initialized plain with `data==NULL, len==0, n==1`, on `cdb_colenc_next`, returns `CDB_E_INVALID_ARG` from the `parse_item` NULL guard (fail-closed, no deref).
    sites: test_parse_item_null_guard
    tests: tests/test_cdb_colenc_ratchet.c::test_parse_item_null_guard

AC4: After reading fewer than `n` items, `cdb_colenc_reader_finish` returns `CDB_E_STATE`; and after a `cdb_colenc_next` error, a subsequent `cdb_colenc_next` returns the same sticky status.
    sites: test_reader_lifecycle_errors
    tests: tests/test_cdb_colenc_ratchet.c::test_reader_lifecycle_errors

AC5: Bit-packed timestamp/edge inputs that are truncated at the points in FR5 yield `CDB_E_TRUNCATED` (and the min-varint-failure case yields its propagated typed status) via `cdb_colenc_validate`.
    sites: test_init_bitpack_truncation
    tests: tests/test_cdb_colenc_ratchet.c::test_init_bitpack_truncation

AC6: After FR1–FR5, any branch still reported unexecuted by gcov for `cdb_colenc.c` is either covered by an added case or recorded as a justified residual (Assumptions); the targeted residual set is empty of reachable branches.
    sites: test_residual_branches
    tests: tests/test_cdb_colenc_ratchet.c::test_residual_branches

AC7: The new test binary builds clean under the project's strict warnings and sanitizers and passes; `tests/CMakeLists.txt` differs from baseline by exactly one added `cdb_add_test(test_cdb_colenc_ratchet)` line and nothing else.
    sites: test_cdb_colenc_ratchet (main/UNITY_BEGIN..END), tests/CMakeLists.txt
    tests: tests/test_cdb_colenc_ratchet.c::main

AC8 (ratchet oracle): The #18 coverage-ratchet gate passes — `src/cdb_colenc.c` line coverage ≥ its recorded baseline and does not regress, having moved toward 100%; `git diff` shows **no change under `src/`** (or, if a UB/testability seam was unavoidable, it is explicitly documented and separately reviewed per Open Questions). *(Non-behavioral: enforced by the coverage gate + diff check, not a unit test.)*

AC9 (hygiene): Every local in the new test file is initialized at its declaration and every pointer is guarded before dereference; tests are hermetic and deterministic (repeatable identical result, no external I/O). *(Non-behavioral: review + sanitizer/static-analysis check.)*

## 6. Data classification
- **Source code & test vectors** (synthetic column bytes, hand-built encoded chunks): **internal**. No personal data.
- **Coverage/gcov artifacts:** **internal**.
- **PII / PHI / cardholder / restricted:** **none**. No real or production data touched; all inputs are literals constructed in-test. No new data at rest or in transit.

## 7. Security, privacy & compliance requirements
- **Abuse/misuse cases are first-class:** FR1–FR5 are negative/abuse paths proving the decoder/encoder **fail closed** (typed status, no deref, no UB) on NULL, bad-arg, truncated, and out-of-range input — reinforcing the existing untrusted-input trust boundary (decoder consumes externally-supplied chunk bytes). This is coverage *and* a security-positive.
- **No weakening of guards:** tests must assert the existing fail-closed statuses; they must not motivate relaxing any validation in `src/`.
- **Trust boundary to (re)confirm in design/review:** `cdb_colenc_reader_init` / `cdb_colenc_next` / `cdb_colenc_validate` over attacker-controlled `data` — already modeled in `cdb_colenc.h`; this increment adds assertions, introduces no new boundary. Flag any proposed UB/testability seam for STRIDE re-check (Tampering/DoS on the parser).
- **Regulatory regime:** none (GDPR/HIPAA/PCI N/A — no personal/cardholder data).
- **Supply chain:** no new dependencies; Unity is the existing vetted third-party harness.

## 8. Assumptions, risks & open questions
- **[Assumption]** All targeted FR1–FR5 paths are reachable through the existing public API without a `src/` seam (confirmed plausible: the `parse_item` NULL guard is reachable via `data==NULL,len==0,n>0`). If FR6/gcov finds an otherwise-unreachable branch, it becomes an Open Question, not a silent src edit.
- **[Assumption / justified residual]** Pure arithmetic-overflow guards gated on absurd `n` (e.g. `packed_bytes` `n > SIZE_MAX/64-1`, `dict_table_words` `n > SIZE_MAX/2`) may be practically unreachable within host memory/buffer limits; if so, record as justified-residual rather than contorting tests. **[Open question]** Does the #18 ratchet target require literal 100% (forcing a seam/annotation for these) or does it accept documented unreachable residuals?
- **[Risk]** Baseline coverage threshold for `cdb_colenc.c` under #18 is not stated here — **[Open question, needs decision before "done"]** what is the exact recorded baseline/target the ratchet asserts, so AC8 has a concrete number?
- **[Open question]** If any path genuinely needs a testability/UB seam, that is a `src/` change requiring separate architect approval and STRIDE re-check — out of scope for this increment unless explicitly authorized.
- **[Risk, low]** Over-fitting tests to current byte layouts; mitigate by asserting on public API status/semantics, mirroring `test_colenc.c` conventions, not internal offsets beyond what existing tests already encode.