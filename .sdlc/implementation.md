Done. Documentation-only change.

**File touched:** `src/cdb_audit.c` — added one comment line above `make_audit_key()` describing the 16-byte audit key layout (sign-bit-flipped big-endian timestamp + big-endian sequence).

No code/logic/signatures/includes/macros altered. This is C (not a Python project), so the Python batteries (ruff/mypy/pytest/bandit) don't apply; the change is a single C comment with no behavioral effect — existing build/tests remain unaffected.

**Test status:** N/A — comment-only, zero behavior change.

**Gate requests:** none (local edit only).