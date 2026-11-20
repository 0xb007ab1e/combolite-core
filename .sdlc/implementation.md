## Summary

**File changed:** `src/cdb_faultdev.c` — added one clarifying comment line directly above `fd_program()`.

**What I implemented:** A single `/* ... */` comment describing `fd_program()`: programs `len` bytes from `buf` into the backing store at `offset`, honoring flash set-without-erase rules and the crash/fault counters.

**Scope adherence:**
- Documentation-only. No code, logic, signatures, bounds checks, includes, macros, or behavior changed anywhere.
- Read the file first; edited only that one file; smallest possible change (one added line).

**Verification note:** This is a C99 embedded codebase, not Python — the Python batteries (ruff/mypy/pytest/bandit/pip-audit) don't apply. The change is a lone comment: it introduces no tokens the compiler sees, cannot alter compilation or behavior, and leaves all existing tests valid. No gate requests; no questions.