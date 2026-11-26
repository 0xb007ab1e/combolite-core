# Requirements Spec — combolite-core: `cdb_lexer.c` test-coverage ratchet (#18)

Brownfield coverage increment. Owner: product/business (ideation). Refs #18. WHAT/WHY only — the architect/engineer own test design & final names.

## 1. Problem & business outcome
`src/cdb_lexer.c` (CMBQL text tokenizer — a parser of untrusted query text) has residual uncovered error/edge/branch paths under the #18 line-coverage ratchet. Untested parser branches are latent correctness/safety risk (buffer over-read/write in the fixed `tmp[64]` number buffer and the `dst_cap`-bounded unescape; fail-closed status on bad input). **Outcome:** C line coverage of `src/cdb_lexer.c` rises measurably toward 100% and the #18 ratchet floor advances, with zero production-behavior change — purchased by new hermetic unit tests, not by relaxing the gate.

**Success metric:** `src/cdb_lexer.c` line coverage strictly increases vs the current #18 baseline (target ≥99%, intent 100%); ratchet gate passes; src diff is test-only.

## 2. Scope & non-goals
**In:** one new hermetic Unity test file (`tests/test_cdb_lexer_ratchet.c`); a single `cdb_add_test(...)` registration line; targeted tests for remaining error/edge/branch/negative paths of the lexer and its token helpers.
**Out / non-goals:**
- No behavior change to `src/cdb_lexer.*` or any production source — **unless** a genuine testability/UB seam is unavoidable, which must be explicitly called out as a flagged, separately-reviewed item (default expectation: zero src diff).
- No edits to `tests/CMakeLists.txt` beyond adding the `cdb_add_test` line(s).
- No new dependencies, no network/filesystem/global state, no refactor of the lexer, no other source files' coverage.
- No parser/compiler-layer tests (covered elsewhere); lexer unit only.

## 3. Stakeholders & users
- **Consumer:** combolite-core maintainers / the #18 coverage-ratchet gate.
- **Author:** test engineer (this worktree).
- **Sign-off:** combolite-core code review (security-focused, since this is untrusted-input parser surface) + green ratchet/CI gates.

## 4. Functional requirements
1. **FR1 — New registered test file.** Add `tests/test_cdb_lexer_ratchet.c`, hermetic, existing Unity style (`setUp`/`tearDown`, `RUN_TEST`), registered via one `cdb_add_test` line; no other `CMakeLists.txt` change.
2. **FR2 — Number literals.** Exercise hex (`0x…`, incl. `0x` with no digits / at EOF), decimal int, float with fraction, exponent (`e`/`E` with optional `+`/`-`), leading-dot float (`.5`), and the `tmp[64]` truncation path (>63-char numeric run).
3. **FR3 — String literals & unescape.** Each quote (`'` `"` `` ` ``); escape cases `\n \r \t \\ \' \" \` \0` and a default/unknown escape; unterminated string; sub-2-length quoted token; `cdb_token_unescape_string` direct-copy (unquoted token), `dst_cap` truncation, and trailing-backslash-at-end.
4. **FR4 — Comments & whitespace.** Line comment `-- … \n`, block comment `/* … */`, **unterminated** block comment (runs to EOF), and mixed whitespace/newlines asserting line/col tracking.
5. **FR5 — Operators & punctuation.** All single-char tokens; multi-char `|> == != <= <> >= `; bare `| = ! < >`; and an unknown byte (`@`/`#`/`?`) yielding `CDB_TOK_ERROR`.
6. **FR6 — Identifiers / keywords / params.** Case-insensitive keyword match, non-keyword ident, `_`-leading ident, `$ident` param, and `$` alone.
7. **FR7 — Peek / EOF.** `cdb_lexer_peek` then `cdb_lexer_next` return the same token (buffered `has_peeked` path); repeated reads past end return `CDB_TOK_EOF` stably.
8. **FR8 — Token helpers.** `cdb_token_equals`, `cdb_token_equals_ci`, `cdb_token_kind_name` across match / mismatch / case-insensitive / NULL-arg and the `default: "KEYWORD"` branch.
9. **FR9 — Negative/abuse paths.** For NULL/invalid inputs, pass NULL (or zero `dst_cap`) and ASSERT the returned status (`CDB_E_INVALID_ARG`); adversarial inputs (truncated, unterminated, oversized) return a typed status only — never crash — validated under the sanitizer build.
10. **FR10 — Ratchet.** Coverage of `src/cdb_lexer.c` increases; #18 gate passes without regression.

## 5. Acceptance criteria (pass/fail oracles)

AC1: `tests/test_cdb_lexer_ratchet.c` exists, builds, and runs green via exactly one new `cdb_add_test(test_cdb_lexer_ratchet)` line; `git diff` shows `tests/CMakeLists.txt` changed by only that line and no `src/**` behavioral change (test-only diff).

AC2: Number-literal tests pass, asserting kind/value for hex, decimal int, fractional float, exponent (`e`/`E` ± sign), leading-dot float, and the >63-char truncation path (no over-read).
    sites: tests/test_cdb_lexer_ratchet.c (number-literal cases exercising cdb_lexer_next)
    tests: tests/test_cdb_lexer_ratchet.c::test_lexer_numbers

AC3: String tests assert each quote char, every handled escape + a default escape, unterminated string, and sub-2-length token; `cdb_token_unescape_string` tests assert direct-copy, `dst_cap` truncation, and trailing-backslash — all returning `CDB_OK` with expected bytes/length.
    sites: tests/test_cdb_lexer_ratchet.c (string + unescape cases exercising cdb_lexer_next, cdb_token_unescape_string)
    tests: tests/test_cdb_lexer_ratchet.c::test_lexer_strings, tests/test_cdb_lexer_ratchet.c::test_unescape

AC4: Comment/whitespace tests assert line `--`, block `/* */`, unterminated block comment reaching EOF, and correct `line`/`col` after embedded newlines.
    sites: tests/test_cdb_lexer_ratchet.c (comment/whitespace cases exercising skip_whitespace_and_comments via cdb_lexer_next)
    tests: tests/test_cdb_lexer_ratchet.c::test_lexer_comments

AC5: Operator tests assert the kind for every single-char token, each multi-char operator (`|> == != <= <> >=`), each bare fallback (`| = ! < >`), and `CDB_TOK_ERROR` for an unknown byte.
    sites: tests/test_cdb_lexer_ratchet.c (operator/punctuation cases exercising cdb_lexer_next)
    tests: tests/test_cdb_lexer_ratchet.c::test_lexer_operators

AC6: Identifier/keyword/param tests assert CI keyword match, plain ident, `_`-ident, `$param`, and lone `$`.
    sites: tests/test_cdb_lexer_ratchet.c (ident/keyword/param cases exercising cdb_lexer_next)
    tests: tests/test_cdb_lexer_ratchet.c::test_lexer_ident_keyword_param

AC7: Peek/EOF tests assert `cdb_lexer_peek` returns the same token subsequently delivered by `cdb_lexer_next` (buffered path), and that EOF is returned stably on repeated calls past end.
    sites: tests/test_cdb_lexer_ratchet.c (peek/EOF cases exercising cdb_lexer_peek, cdb_lexer_next)
    tests: tests/test_cdb_lexer_ratchet.c::test_lexer_peek_eof

AC8: Token-helper tests assert `cdb_token_equals`/`_ci` for match, mismatch, length-mismatch, case-insensitive, and NULL args, plus `cdb_token_kind_name` across representative kinds including the `default` ("KEYWORD") branch.
    sites: tests/test_cdb_lexer_ratchet.c (helper cases exercising cdb_token_equals, cdb_token_equals_ci, cdb_token_kind_name)
    tests: tests/test_cdb_lexer_ratchet.c::test_token_helpers

AC9: Negative/abuse tests pass NULL `tok`/`dst` (and zero `dst_cap`) and ASSERT `CDB_E_INVALID_ARG`; adversarial inputs (truncated/unterminated/oversized) complete with a typed status and no crash. Full file runs clean under the project's ASan+UBSan build (zero sanitizer diagnostics).
    sites: tests/test_cdb_lexer_ratchet.c (negative/abuse cases exercising cdb_token_unescape_string, cdb_lexer_next)
    tests: tests/test_cdb_lexer_ratchet.c::test_negative_paths

AC10: After the change, measured line coverage of `src/cdb_lexer.c` (gcov/llvm-cov) is strictly greater than the #18 baseline and the #18 ratchet gate passes; coverage does not regress on any other file.

AC11: Every local in the new test file is initialized at declaration and every pointer is guarded before deref (gate-friction avoidance); file passes the project's lint/format/static gates with zero findings.

AC12: If any src testability/UB seam proves unavoidable, it is explicitly documented in the PR (what, why, why no test-only alternative) and raised for separate review; absent such a note, `src/**` carries no behavioral diff.

## 6. Data classification
- **Tokenized input in tests:** synthetic CMBQL literals only — **public / internal** (hand-written test strings). No real query data.
- **Source/test code:** **internal**.
- **No PII / PHI / cardholder / restricted data** touched. No production data in tests (master §5). No secrets, no network, no filesystem.

## 7. Security, privacy & compliance
- **Trust boundary (flag for design/threat-model, not modeled here):** `untrusted query text → cdb_lexer`. The lexer copies numeric runs into a fixed `tmp[64]` stack buffer and unescapes into a caller `dst_cap` buffer — classic over-read/over-write surfaces (**CWE-125/-787**) plus numeric conversion (**CWE-190** via `strtoull`/`strtoll`/`strtod`). These tests are the abuse-path proof that each stays bounded and fail-closed (master §4 adversarial testing; `std-cwe`).
- **Abuse/misuse cases required (FR9/AC9):** unterminated string & block comment, oversized/truncated literals, hex with no digits, NULL/zero-cap unescape — each must yield a typed status or safe token, never UB; verified under ASan/UBSan.
- **Authz/regulatory:** none in scope (unit tests, no runtime data, no auth surface). No GDPR/HIPAA/PCI applicability.
- **No secrets** in code or fixtures.

## 8. Assumptions, risks & open questions
- **Assumption:** all target branches are reachable through the existing public API (`cdb_lexer_init/next/peek`, `cdb_token_*`) — initial source read shows no seam is needed. *(Risk if false → AC12.)*
- **Assumption:** `cdb_add_test` auto-discovers `tests/test_<name>.c`; only the registration line is needed (confirm against the `cdb_add_test` function definition in `tests/CMakeLists.txt`).
- **Risk:** `lexer_advance_char`'s `pos >= len` early-return may be unreachable via public API (guarded by callers) — reaching true 100% could be blocked by a defensively-dead branch. **Open question:** is 100% a hard floor, or does the #18 ratchet accept the achievable max with the residual documented as defensive/unreachable? *(Needs decision before "done" if a branch proves unreachable without a seam.)*
- **Risk:** sanitizer build must be the one the gate runs; confirm the ASan/UBSan target name before asserting AC9.
- **Open question:** exact #18 baseline coverage number and whether the ratchet compares line-only or line+branch — determines the AC10 threshold.