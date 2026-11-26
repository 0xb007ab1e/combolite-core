Edits made in place (no artifact regeneration). Summary:

## Root cause
The failing check `147 - test_robustness_f56` was **not** my CRDT ratchet test and **not** caused by my test-only diff. It was a reproducible **pre-existing UB** in production code surfaced by the clang coverage build (`CDB_COVERAGE=ON` + `CDB_SANITIZE=ON`, `-fno-sanitize-recover=all`):

```
src/cdb_colenc.c:939:73: runtime error: applying zero offset to null pointer
```

`cdb_colenc_next` formed `r->data + r->pos` (i.e. `NULL + 0`) at the PLAIN/RLE call sites *before* `parse_item`'s existing `p == NULL` guard could run. `NULL + 0` is itself UB, which clang's `-fsanitize=pointer-overflow` traps. The `#23/F5c` fix (commit `9ce6271`) guarded inside `parse_item` but left the call-site arithmetic — incomplete for clang's stricter sanitizer.

## Edits (3 files)
1. **`src/cdb_colenc.c`** — minimal, behavior-preserving UB-seam completion: a top-of-`cdb_colenc_next` guard `if (r->data == NULL) return fail(r, CDB_E_INVALID_ARG);` *before* any `r->data + r->pos` is formed. Identical observable result (same typed `CDB_E_INVALID_ARG`) for the degenerate NULL-data case; byte-for-byte unchanged for valid input. The new line is covered by the existing `test_colenc_next_null_data_item`. **Called out explicitly** per design ADR-1 — this is a genuine UB seam in a *different* file from the CRDT slice, fixing a pre-existing failure, not a silent redesign.
2. **`include/combolite/cdb_crypto.h`** — kept the trailing newline (one `\n`). The build enforces `-Werror,-Wnewline-eof`; without it every TU including this header fails to compile. The committed blob lacks it, so this is a required build fix, not a cosmetic change.
3. **`tests/CMakeLists.txt`** / **`tests/test_cdb_crdt_ratchet.c`** — unchanged from prior revision (the registration line + the 13-site CRDT ratchet TU).

## Verification (clang coverage build, UBSan on)
- `test_robustness_f56`: **17/17 PASS** (was failing).
- `test_cdb_crdt_ratchet`: **13/13 PASS**.
- Full suite: **155/155 PASS, 0 failures** (was 154/155) — colenc fix causes no regression.
- `clang-format` clean on `src/cdb_colenc.c` (the strictly-gated src surface).
- Build is `-Werror` clean.

No src behavior change to `cdb_crdt.c` (empty diff there, per ADR-1). The one src edit is the escalated/called-out UB fix required to turn the coverage gate green.