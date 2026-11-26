Everything needed is in hand. This is a single-file, test-only brownfield slice. Design below.

---

# Design — `cdb_lexer.c` coverage-ratchet test (#18)

## 1. Context & constraints
- **Brownfield, test-only.** Deliverable = one new hermetic Unity file `tests/test_cdb_lexer_ratchet.c` + exactly one `cdb_add_test(test_cdb_lexer_ratchet)` registration line. Zero `src/**` behavioral diff (AC1/AC12).
- **Single module by mandate.** Parallel-edit atomicity (master §1): the one test file and the single `tests/CMakeLists.txt` line are touched by exactly one slice. Splitting AC groups into separate modules would make multiple slices edit the *same* `test_cdb_lexer_ratchet.c` and the *same* CMakeLists line — forbidden. Therefore **one engineer module**, internally organized into the nine AC-named test functions.
- Existing style confirmed: `#include "unity.h"` + `#include "cdb_lexer.h"`, `void setUp(void){}` / `void tearDown(void){}`, `TEST_ASSERT_EQUAL(...)`, `main()` with `UNITY_BEGIN()/RUN_TEST/UNITY_END`. Header include dir `src/` is on the test target's include path. `combolite` lib exports all SUT symbols.

## 2. Components (SUT surface under test)
Public API in `cdb_lexer.h` — the only seam; no statics are reached directly (reached transitively via `cdb_lexer_next`):

| Component | Reached by test fn | Internal branches targeted |
|---|---|---|
| `cdb_lexer_init` | all | init state |
| `cdb_lexer_next` | numbers/strings/comments/operators/ident/peek/negative | number (hex/`0x`-nodigit/dec/float/dot/exp/`tmp[64]` trunc), string (3 quotes/escape/unterminated), `skip_whitespace_and_comments` (`--`, `/* */`, unterminated block), operator switch (all single + `|> == != <= <> >=` + bare fallbacks + `default→ERROR`), ident/keyword (CI match + `_`), param (`$ident`, lone `$`), EOF |
| `cdb_lexer_peek` | peek/EOF | `has_peeked` buffered path, stable EOF |
| `cdb_token_unescape_string` | unescape/negative | direct-copy (unquoted), `len<2`, each escape + default, `dst_cap` truncation, trailing-`\`, NULL/`dst_cap==0`→`CDB_E_INVALID_ARG` |
| `cdb_token_equals` / `_ci` | helpers | match / mismatch / length-mismatch / CI / NULL→0 |
| `cdb_token_kind_name` | helpers | representative kinds + `default:"KEYWORD"` |

## 3. Interfaces (test → SUT contract)
- **Number/string/operator/ident/comment/peek paths:** `cdb_lexer_init(&lex, src, strlen(src))` → repeated `cdb_lexer_next(&lex, &tok)`; assert `== CDB_OK` then assert `tok.kind` (and `tok.num_val.i64/.f64`, `tok.line`, `tok.col`, `tok.len` as relevant).
- **Unescape:** build/obtain a `cdb_token`, call `cdb_token_unescape_string(&tok, dst, dst_cap, &out_len)`; assert returned `cdb_status` and `dst` bytes + `out_len`.
- **Negative:** `cdb_token_unescape_string(NULL, dst, cap, &n)`, `(&tok, NULL, cap, &n)`, `(&tok, dst, 0, &n)` → assert `CDB_E_INVALID_ARG`; `cdb_token_equals(NULL, "x")`/`(&tok, NULL)` → assert `0`. Adversarial *input strings* (truncated/unterminated/oversized numeric run) through `cdb_lexer_next` → assert typed status, no crash (ASan/UBSan clean). **Do not pass NULL `lex`/`out_tok` to `cdb_lexer_next`/`_peek`** — those are unchecked in src; passing NULL would be UB, not a tested contract (FR9 scopes NULL to the unescape/equals helpers only).

## 4. Data flow
```
hand-written CMBQL literal (const char* in test, .rodata)
   → cdb_lexer_init  → lex{src,len,pos,line,col}
   → cdb_lexer_next  → skip_whitespace_and_comments → classify
                      → [number] memcpy into tmp[64] (bounded) → strtoull/strtoll/strtod
                      → [string] scan to quote/EOF
                      → cdb_token{kind,start,len,num_val,...}
   → (optional) cdb_token_unescape_string → caller dst[dst_cap] (bounded)
   → TEST_ASSERT_* on kind/value/len/status
```
All data synthetic, stack/`.rodata`, no heap, no FS, no network, no clock, no global mutable state → hermetic and deterministic.

## 5. Trust boundaries — STRIDE
Single boundary: **untrusted CMBQL query text → `cdb_lexer`** (spec §7). These tests are the abuse-path proof that it stays bounded/fail-closed.

| STRIDE | At this boundary | Test coverage / assertion |
|---|---|---|
| **S**poofing | n/a (no identity) | — |
| **T**ampering | malformed input mutating lexer state | unterminated string & block comment, truncated input → stable typed token, cursor never past `len` |
| **R**epudiation | n/a (unit, no audit) | — |
| **I**nfo disclosure | **over-read** of `tmp[64]` / source past `len` (CWE-125) | `>63`-char numeric run (`tmp` truncation), `0x`-no-digit, trailing-`\` at string end — assert correct result, ASan proves no over-read |
| **D**oS | unbounded scan / recursion | unterminated block comment & string run to EOF and terminate; no recursion in lexer |
| **E**oP | **over-write** of caller `dst` (CWE-787), numeric overflow (CWE-190) | `dst_cap` truncation + `dst_cap==0`/NULL → `CDB_E_INVALID_ARG`; oversized numeric via `strtoull/strtoll/strtod` yields typed INT/FLOAT, no UB — ASan+UBSan clean (AC9) |

CWE mapping (spec §7, `std-cwe`): CWE-125/-787/-190 all have an explicit adversarial test; the file is the deterministic fail-closed proof (`topic-testing` adversarial, master §4).

## 6. ADRs (key decisions)
- **ADR-1 — Single test module, not per-AC split.** Rationale: parallel-edit atomicity (one file, one CMakeLists line). Consequence: the nine AC functions are organized *within* one slice; the implementation phase builds it as one engineer task. Alternative (one module per AC group) rejected — collides on the shared file.
- **ADR-2 — Black-box through public API only; no src seam.** Confirmed by source read: every target branch is reachable via `cdb_lexer_init/next/peek` + `cdb_token_*`. No testability/UB seam introduced → honors AC12 "zero src diff." If an engineer finds a branch *unreachable* without a seam, STOP and return it as a flagged AC12 item for separate review — do not edit src silently.
- **ADR-3 — Residual defensive branch accepted, not forced.** `lexer_advance_char`'s `if (pos >= len) return '\0';` (src lines 194–195) is guarded by every caller (`while (pos < len)` / post-`skip`), so it is plausibly **defensively dead** and may not be coverable via the public API without a seam. Decision: pursue the intent-100% target via all reachable branches; if this lone branch remains, document it as defensive/unreachable in the PR and let the #18 ratchet accept the achievable max (spec §8 open question). Do **not** add a seam to hit one defensive line.
- **ADR-4 — NULL-pointer negatives scoped to NULL-checking functions.** Pass NULL only to `cdb_token_unescape_string`/`cdb_token_equals(_ci)` (which fail closed with `CDB_E_INVALID_ARG`/`0`). `cdb_lexer_next/_peek` do not null-check their args; testing them with NULL would assert UB, not contract. Negative coverage of the lexer uses adversarial *input strings* instead.
- **ADR-5 — Gate-friction hygiene (AC11).** Every local initialized at declaration; every pointer guarded before deref; `memset(&tok,0,sizeof tok)` before first use where a struct is read pre-call; assert status before reading out-params. Keeps the strict-warnings (`CDB_WARNINGS`) + static gates and ASan/UBSan clean.

## 7. Test-function map (names are the behavioral-gate sites — kept consistent with spec `tests:` sub-lines)
`test_lexer_numbers` (AC2) · `test_lexer_strings` + `test_unescape` (AC3) · `test_lexer_comments` (AC4) · `test_lexer_operators` (AC5) · `test_lexer_ident_keyword_param` (AC6) · `test_lexer_peek_eof` (AC7) · `test_token_helpers` (AC8) · `test_negative_paths` (AC9). All registered in `main()` via `RUN_TEST`; file registered once via `cdb_add_test(test_cdb_lexer_ratchet)`.

## 8. Verification (definition of done)
Build + run green under the project's standard and **ASan+UBSan** targets; `git diff` shows only `tests/test_cdb_lexer_ratchet.c` (new) and a one-line add to `tests/CMakeLists.txt`; measured `src/cdb_lexer.c` line coverage strictly > #18 baseline with no other-file regression (AC10). **Gate status: not yet run** (design phase). **No gated actions** (no commit/push/PR) — those remain human-gated.

---

## MODULE MANIFEST

```json
{"modules": [
  {"name": "test_cdb_lexer_ratchet", "paths": ["tests/test_cdb_lexer_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity test file raising src/cdb_lexer.c line coverage toward 100% via public API only (black-box). Implements the nine AC-named test functions: test_lexer_numbers (AC2: hex/0x-no-digit/dec/fractional/exp e|E±/leading-dot/>63-char tmp[64] truncation), test_lexer_strings + test_unescape (AC3: three quote chars, every escape + default, unterminated, sub-2-len, direct-copy/dst_cap-truncation/trailing-backslash), test_lexer_comments (AC4: -- line, /* */ block, unterminated block to EOF, line/col after newlines), test_lexer_operators (AC5: all single-char + |> == != <= <> >= + bare | = ! < > + unknown byte CDB_TOK_ERROR), test_lexer_ident_keyword_param (AC6: CI keyword, plain/_-ident, $param, lone $), test_lexer_peek_eof (AC7: peek==next buffered path, stable EOF), test_token_helpers (AC8: equals/_ci match|mismatch|len-mismatch|CI|NULL, kind_name reps + default KEYWORD), test_negative_paths (AC9: NULL tok/dst + dst_cap==0 -> CDB_E_INVALID_ARG, adversarial input strings typed-status/no-crash under ASan+UBSan). Register with exactly one cdb_add_test(test_cdb_lexer_ratchet) line; no other CMakeLists change; zero src behavioral diff (if a seam proves unavoidable, STOP and return an AC12 flag). All locals initialized at declaration, all pointers guarded before deref (AC11).", "depends_on": []}
]}
```

---

### Return summary
- **Built (design):** one test-only module `test_cdb_lexer_ratchet` → `tests/test_cdb_lexer_ratchet.c` + one `cdb_add_test` line in `tests/CMakeLists.txt`. Full component/interface/data-flow/STRIDE map and nine AC-named test functions specified above.
- **Decisions/ADRs:** ADR-1 single-module (atomicity) · ADR-2 black-box, no src seam · ADR-3 accept the `lexer_advance_char` defensive-dead branch, don't force a seam · ADR-4 NULL negatives scoped to null-checking helpers only · ADR-5 gate-friction hygiene.
- **STRIDE:** single boundary (untrusted query text → lexer); T/I/D/E each with an explicit adversarial test proving bounded/fail-closed (CWE-125/-787/-190); ASan+UBSan clean required.
- **Test + gate status:** none run (design phase).
- **Gate requests awaiting human approval:** none yet — commit/push/PR remain human-gated and are not requested here.
- **Further-delegation needs:** none — one engineer slice; the module is deliberately single because the shared test file + CMakeLists line cannot be split without violating parallel-edit atomicity.
- **Open item for engineer:** if any target branch (notably `lexer_advance_char pos>=len`) is unreachable via the public API, return an AC12 flag rather than editing `src/**`.