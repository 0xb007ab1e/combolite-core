Done. Doc-only change.

**File changed:** `src/cdb_blob.c`

**What I did:** Added a single clarifying comment line immediately above `cdb_blob_write_chunk()` describing its behavior (appends `len` bytes into the writer's current overflow-page scratch buffer, spills to a freshly allocated page when full, updates running content hash). Read the file first; no code, logic, signatures, bounds checks, includes, or macros touched anywhere.

**Verification:** `git diff` confirms exactly `1 file changed, 1 insertion(+)` — the smallest possible change. The repo is C99 (not Python), so the Python batteries (ruff/mypy/pytest/bandit) don't apply; comment-only edit introduces no behavioral or build change.

**Gate requests / questions:** none. No commit/push performed (gated).