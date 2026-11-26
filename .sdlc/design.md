# Design — Coverage Ratchet Increment: `src/cdb_audit.c` (ref #18)

Test-only brownfield increment. Full design at `.sdlc/design.md`. Zero `src/` change (AC7). One new hermetic Unity TU + one `cdb_add_test` line.

## Components / interfaces
SUT = existing public audit API (`cdb_audit_verify` / `cdb_audit_query` / `cdb_audit_log`, static `audit_reload_head`) — **unchanged**. New TU `tests/test_cdb_audit_ratchet.c` consumes Unity + faultenv + `cdb_index_*` + `cdb_crypto_hash_*`, crafting synthetic records at the engine's byte layout (`AUDIT_OFF_*`, `AUDIT_HDR_LEN`, `CDB_SIGNATURE_SIZE==64`), exactly as `test_audit_cov.c` already does.

## Test → uncovered branch map
| Test (= AC site) | Target in `cdb_audit.c` | Asserted fail-closed outcome |
|---|---|---|
| `test_audit_bad_sig_trailer_len` | L365 `sig_len∉{0,64}` | `CDB_OK`, `*valid==0` |
| `test_audit_query_payload_cap_exceeded` | L474/478 cap-exhausted else | `*count==3`, early `payload!=NULL`, overflow `payload==NULL` + len |
| `test_audit_reload_skips_malformed` | `audit_reload_head` L163 false branch | re-init + log OK; verify `*valid==1` (head intact) |
| `test_audit_reload_scan_fault` | reload L156–162 / verify L337 / query L446 scan returns | verify & query each `!=CDB_OK` |
| `test_audit_self_hash_mismatch` | L384 `*valid=0` | `CDB_OK`, `*valid==0` |
| `test_audit_query_zero_payload_with_buf` | L474 pred false via `plen==0` | `*count==1`, `payload==NULL` |

Excluded by scope (need src seam / identity-coordinator fixtures): crypto hash error returns, signing/sig-verify, baton-granted append, `have_clk==1` clock fallback. AC6 is a **delta** (strictly-greater line %, no regression), not 100%.

## Trust boundary (STRIDE) — *stored record bytes → verifier/parser*
No new boundary (test-only); hardens coverage of the existing untrusted-on-disk parse boundary. Tampering (bad hash/sig → `*valid=0`), DoS (payload-cap bound; mid-scan fault → status propagates, never false-valid), Repudiation (reload skips malformed, chain still verifies). Every negative asserts the fail-closed value — anti-coverage-theater (AC5). All data synthetic; no secrets/PII.

## Key ADRs
- **ADR-1** zero `src/` change — craft records at engine layout (seam only via FR7 gate request if genuinely unavoidable).
- **ADR-2** new TU, not an edit of `test_audit_cov.c` (atomic/reviewable; one `cdb_add_test` line only).
- **ADR-3** per-TU oracle is coverage **delta**, not 100% (crypto/signing/baton/clock out of scope).
- **ADR-4** FR4 fault placement is experiment-tuned; oracle = `!=CDB_OK` propagation + AC6 delta; unreachable line → FR7 escalation, never a silent seam.
- **ADR-5** gate-friction hygiene: locals init-at-decl, pointers guarded, NULL/negative inputs assert returned status, header + each test cite #18 + spec 10.6/10.7/12.7 (AC9/AC10).

Site names above are kept **consistent** with the ideation `sites:`/`tests:` sub-lines (AC1–AC4 verbatim; AC5 → `test_audit_self_hash_mismatch` + `test_audit_query_zero_payload_with_buf`, both in the same file, so file-level traceability holds).

## MODULE MANIFEST

```json
{"modules": [
  {"name": "audit_ratchet_tests", "paths": ["tests/test_cdb_audit_ratchet.c", "tests/CMakeLists.txt"], "purpose": "New hermetic Unity TU covering residual fail-closed branches of src/cdb_audit.c (FR1-FR5: bad sig-trailer len, query payload-cap exhaustion, reload-head skip-malformed, reload/scan I/O-fault propagation, self-hash mismatch, zero-payload-with-buf); every negative asserts fail-closed outcome (*valid==0 / CDB_E_CORRUPT / status!=CDB_OK); locals init-at-decl, pointers guarded, cites #18 + spec 10.6/10.7/12.7; registered via a single cdb_add_test(test_cdb_audit_ratchet) line (no other CMake change). Zero src/ change.", "depends_on": []}
]}
```

## Status / gates
- **Tests/gates:** none run yet — design phase. Implementation phase builds the slice, then runs the suite + `-DCDB_COVERAGE=ON` to confirm AC6 (strictly-greater line coverage of `src/cdb_audit.c`, no regression).
- **Gate requests awaiting human approval:** none now. **Conditional FR7 trigger:** if the FR4 scan-fault line proves unreachable without a `src/` testability seam, the engineer STOPS and returns a gate request (no autonomous seam).
- **Further delegation:** 1 engineer for module `audit_ratchet_tests` (single cohesive TU + its registration line; no parallel-edit split needed).
- **Commit/push:** gated — not performed.