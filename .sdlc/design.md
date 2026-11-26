Verified against source. Assumption **A1 confirmed**: `cdb_hostfile.fd`/`.flags` are public struct fields → tests invalidate the fd via `close(hf.fd)` to drive `CDB_E_IO`/fstat-fail hermetically with **zero src seam**. Non-ENOENT `hf_errno_status` reachable hermetically by opening an existing **directory** (EISDIR) — also no seam. Design below.

---

# Design — cdb_hostfile.c Coverage Ratchet (#18, brownfield test-only)

## 1. Overview
Test-only increment. One new hermetic Unity suite `tests/test_cdb_hostfile_ratchet.c` + one `cdb_add_test` line. **No `src/**` change** (FR6/AC9 → empty src diff). Raises line/branch coverage of `src/cdb_hostfile.c` toward 100% by exercising the error/edge/branch paths `tests/test_hostfile.c` leaves uncovered.

## 2. Components
| Component | Role |
|---|---|
| `tests/test_cdb_hostfile_ratchet.c` | new Unity suite; 7 test fns (1 per behavioral AC) + `setUp`/`tearDown` + `main` |
| `tests/CMakeLists.txt` (1 added line) | `cdb_add_test(test_cdb_hostfile_ratchet)` registration only |
| SUT (unchanged) | `src/cdb_hostfile.c` via public `combolite/cdb_storage.h` wrappers + `cdb_hostfile_open` |

## 3. Interfaces (public only — no internal access)
- Open: `cdb_hostfile_open(&hf, path, flags, &st)`; flags `CDB_HOSTFILE_{CREATE,READONLY,EXCL}`.
- Ops via inline wrappers: `cdb_storage_{read,program,erase,sync,size,truncate,close}`.
- **Testability lever (public struct, not a seam):** `hf.fd`, `hf.flags` are public; `close(hf.fd)` invalidates the descriptor → next op's syscall returns `EBADF` (non-EINTR) → typed `CDB_E_IO`. No mocks, no function-pointer injection.

## 4. AC → test-fn → covered path (named-site traceability, kept verbatim from spec)
| AC | Test fn (site) | Path covered | How (hermetic) |
|---|---|---|---|
| AC1 | `test_offset_overflow_rejected` | `hf_offset_ok` false on read/program/truncate → `CDB_E_INVALID_ARG` | offset `= (uint64_t)INT64_MAX + 1u` |
| AC2 | `test_io_error_on_invalid_fd` | read `n<0`, pwrite `n<0`, fsync fail, `hf_size` fstat fail, truncate fail → `CDB_E_IO`; **non-ENOENT `hf_errno_status`** | `close(hf.fd)` then each op; + open existing **dir** (EISDIR) for non-ENOENT |
| AC3 | `test_readonly_mutators_rejected` | `hf_erase`/`hf_truncate` → `CDB_E_READ_ONLY`; `hf_sync` readonly early-return → `CDB_OK` | open `READONLY` |
| AC4 | `test_open_null_args_rejected` | open NULL `hf`/`path`/`out` → `CDB_E_INVALID_ARG` (each) | pass `NULL` explicitly, ASSERT status |
| AC5 | `test_excl_without_create_rejected` | `EXCL & !CREATE` → `CDB_E_INVALID_ARG` | flags `EXCL` alone |
| AC6 | `test_excl_create_then_exists` | fresh `CREATE|EXCL` → OK; repeat → `EEXIST`→`CDB_E_EXISTS` | two opens, same path |
| AC7 | `test_double_close_idempotent` | `hf_close` `fd<0` branch, no double-close | close twice |

AC8 (coverage% oracle: `llvm-cov report`), AC9 (empty src diff / seam-justification), AC10 (one CMake line + `ctest` green) are measurement/process oracles — not test fns.

## 5. Data flow
`test fn → cdb_storage_* inline wrapper → hostfile_ops fn ptr → POSIX pread/pwrite/fsync/fstat/ftruncate/open → kernel`. Test-controlled inputs: `flags`, `offset` (overflow), descriptor validity (`close(fd)`), path target (file vs dir). All synthetic bytes under `CDB_TEST_TMPDIR`, unlinked/rmdir'd in `tearDown`.

## 6. Trust boundaries (STRIDE) — surface only, no new boundary
Single relevant boundary: **above-layer inputs (offset/len/flags/path) → `cdb_hostfile` → OS syscalls**. Test-only work adds nothing; it *asserts complete mediation* there.
- **S**poofing — n/a (local fd, no identity).
- **T**ampering — torn/short writes: existing `test_hostfile` covers `CDB_E_TRUNCATED`; EINTR-retry resilience is the residue (see ADR-001).
- **R**epudiation — n/a (no audit surface in backend).
- **I**nformation disclosure — 0600 mode already asserted by `test_hostfile` (§6 spec); not re-litigated.
- **D**oS / resource — integer-overflow offset (**CWE-190**) must fail closed, not allocate/seek wild → AC1 asserts `CDB_E_INVALID_ARG`.
- **E**levation — stale/bad fd (**EBADF**) and NULL deref must return typed status, never crash/UB → AC2/AC4 fail-closed asserts. This is the security value: proves boundary validation is honest so the engine's crash-safety reliance on typed status holds.

## 7. Key ADRs
- **ADR-001 — No src seam; `close(fd)` drives I/O-error paths (OQ1 → option a).** Invalidate the public `hf.fd` to reach `n<0`/fstat-fail/fsync-fail/ftruncate-fail (`EBADF`, non-EINTR). Keeps `src/**` diff empty (FR6/AC9). **EINTR `continue` branches** in `hf_read`/`hf_program`/`hf_sync`/`hf_truncate`/open-loop are **hermetically unreachable without signal injection or a function-pointer seam** → documented residue, ratchet raised to the hermetically-reachable maximum, any seam deferred to a separate issue. *No AC9 seam introduced.*
- **ADR-002 — Non-ENOENT `hf_errno_status` via EISDIR, not mocking.** `open(<existing dir>, O_RDWR)` → `EISDIR` (non-ENOENT) → `CDB_E_IO`. Hermetic; `mkdir` in the test, `rmdir` in `tearDown`.
- **ADR-003 — Mirror `test_hostfile.c` style; single atomic slice.** `setUp`/`tearDown` unlink pattern, `CDB_TEST_TMPDIR`, Unity asserts, `_POSIX_C_SOURCE 200809L`, strict-warning clean. Test file + its one CMake registration line are one engineer slice (one module) — splitting a 1-line CMake edit into its own parallel slice would needlessly contend the shared `tests/CMakeLists.txt`.
- **ADR-004 — Gate-friction hygiene (FR5) baked in.** Every local initialized at declaration; every pointer guarded before deref; NULL/overflow/invalid-fd paths pass the bad value then ASSERT the returned typed status (never deref-then-crash). Overflow literal `(uint64_t)INT64_MAX + 1u`.
- **ADR-005 — Fully hermetic teardown.** `tearDown` unlinks the temp file **and** `rmdir`s the EISDIR temp directory; no shared mutable state beyond per-pid temp paths; no network/clock.

## 8. Risks / residue
- EINTR retry lines remain uncovered (ADR-001) — documented, not failed (OQ1 recommendation a). If #18's floor demands 100% incl. EINTR, that escalates to a separate, reviewed seam issue (AC9) — out of this slice.
- If measured coverage after this suite shows an *additional* reachable branch missed, extend the matching AC's test fn (no new file/fn-name needed; keeps traceability).

---

## MODULE MANIFEST

```json
{"modules": [
  {"name": "hostfile_ratchet_tests", "paths": ["tests/test_cdb_hostfile_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity suite tests/test_cdb_hostfile_ratchet.c covering cdb_hostfile.c uncovered error/edge/branch paths via 7 test functions (test_offset_overflow_rejected, test_io_error_on_invalid_fd, test_readonly_mutators_rejected, test_open_null_args_rejected, test_excl_without_create_rejected, test_excl_create_then_exists, test_double_close_idempotent) plus setUp/tearDown/main; invalidates public hf.fd and opens an existing directory (EISDIR) to drive I/O and non-ENOENT paths with NO src seam; registered by exactly one added cdb_add_test(test_cdb_hostfile_ratchet) line in tests/CMakeLists.txt. No src/** change (FR6/AC9).", "depends_on": []}
]}
```

**Returned summary**
- **Built (design):** one test-only module, single engineer slice; 7 test fns mapped 1:1 to behavioral ACs with verbatim site/test names for named-site traceability.
- **Decisions/ADRs:** ADR-001 (no seam; `close(fd)` for I/O errors; EINTR residue deferred — resolves OQ1 → option a), ADR-002 (EISDIR for non-ENOENT), ADR-003 (mirror style, single module), ADR-004 (FR5 hygiene), ADR-005 (hermetic teardown). **A1 confirmed** against `cdb_storage.h`.
- **STRIDE:** OS-syscall boundary; no new boundary; security value = fail-closed on CWE-190 overflow + EBADF/NULL.
- **Gate status:** oracles identified — AC8 `llvm-cov report` per-file line%, AC9 empty `src/**` diff, AC10 one CMake line + `ctest`. Not yet run (design phase).
- **Gate requests awaiting human approval:** none (test-only, no commit/push/deploy performed).
- **Further-delegation needs:** none — single slice; one engineer suffices.