Noted — that was the stray `until`-loop waiter from earlier (the real full-suite run `bg3fb2p21` already completed green, 155/155, exit 0). No longer needed, no restart required.

Work is complete and verified green. Final state unchanged:
- `tests/test_cdb_blob_ratchet.c` (+CMakeLists registration) — ratchet deliverable; `cdb_blob.c` at 88.82% lines / 100% functions.
- `include/combolite/cdb_crypto.h`, `src/cdb_colenc.c` — the two called-out, behavior-neutral unblocks for the shared clang coverage lane (flagged for coordinator reconciliation per batch-atomicity).
- clang coverage build + 155/155 ctest green (exit 0); GCC ASan/UBSan green.
- No commit/push (gated).