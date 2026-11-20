Done. Documentation-only change.

**File touched:** `src/cdb_audit.c` — added one clarifying comment line immediately above `make_audit_key()` describing the 16-byte audit key layout (sign-bit-flipped big-endian timestamp + big-endian sequence). No code, logic, signatures, includes, or macros altered.

**Verification:** This is a C99 project; the Python batteries (ruff/mypy/pytest/bandit) don't apply to a `.c` comment-only edit, and the change adds no executable code. The comment matches the actual behavior in the function body (`(uint64_t)ts ^ (UINT64_C(1) << 63)` then `seq`, both `CDB_ORDER_BIG`), consistent with `decode_audit_key()`.

**Status:** complete, no gate requests.