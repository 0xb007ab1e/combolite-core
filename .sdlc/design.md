## Design — cdb_page.c Coverage Ratchet Increment (refs #18)

### Context
Brownfield, test-only increment. Target: raise C line coverage of `src/cdb_page.c` (page seal/open codec — the at-rest-encryption + integrity trust boundary) toward 100% by covering uncovered fail-closed branches. **Zero `src` behavioral diff** (AC11). One new Unity test file + one `cdb_add_test` registration line. Confirmed against source: status enum (`CDB_E_MALFORMED=-4`, `CDB_E_OVERFLOW=-6`, `CDB_E_UNSUPPORTED=-9`, `CDB_E_CORRUPT=-13`, `CDB_E_SECURITY=-20`, `CDB_E_INVALID_ARG=-1`), AEAD constants (`CDB_AEAD_AES_256_GCM=1`, `CDB_AEAD_NONCE_SIZE=12`), header layout.

### Components
Single deliverable: `tests/test_cdb_page_ratchet.c` — a standalone Unity executable linked against `combolite` + `combolite_testing` + `unity` (via `cdb_add_test`). No production component added or changed. No new library, no public-API surface.

### Interfaces (exercised, all existing/public)
- `cdb_page_header_size` / `cdb_page_slot_size` / `cdb_page_capacity` — invalid-format + tiny-page defaults.
- `cdb_page_peek(const uint8_t*, size_t, fmt, order, cdb_page_header*)` — marker, reserved-byte, disk-len malformations.
- `cdb_page_seal_crypto(uint8_t*, …, const uint8_t *key, uint32_t track, const cdb_page_header*)` — NULL-key, narrow-overflow, compact tamper-evident refusal.
- `cdb_page_open_crypto(uint8_t*, …, const uint8_t *key, …, cdb_page_header*)` — NULL-key SECURITY, encrypted-store malformation, CRC trailer-padding malformation.
- Helpers for crafting bytes: `cdb_store_u16/u32/u64` (`cdb_endian.h`), `cdb_crc32c` (`cdb_crc32c.h`).

### Data flows & fixtures
All in-memory, hermetic. `static uint8_t page[…]` buffers; `cdb_page_header` built via a local `sample()` helper (mirror `test_page.c`); synthetic constant key via `memset`. Craft-malformed pattern: seal a valid page, mutate specific bytes, **recompute CRC** where the malformation (not the checksum) is the asserted cause. For encrypted-store-nonzero: mutate the header store-id field after seal → `cdb_page_open_crypto` returns `CDB_E_MALFORMED` *before* AEAD decrypt (the `h->store_id != 0` guard precedes `aead_decrypt`), so no valid decrypt needed — fully hermetic. No file/network/clock/shared state; `setUp`/`tearDown` empty; `main` with `UNITY_BEGIN`/`UNITY_END`.

### Trust boundary (STRIDE) — the page seal/open codec
The boundary is **untrusted on-disk bytes → decoded `cdb_page_header`**. This increment is its abuse-case proof.
- **S/poofing** — N/A at this layer (keys supplied by caller).
- **T/ampering** — tampered header/trailer bytes must fail closed: marker mismatch → `CDB_E_CORRUPT`; reserved-byte/store/padding violations → `CDB_E_MALFORMED` (AC3, AC7). Covered.
- **R/epudiation** — N/A (no logging in codec).
- **I/nformation disclosure** — NULL-key on an encrypted/tamper-evident page must never yield plaintext/success: seal → `CDB_E_INVALID_ARG`, open → `CDB_E_SECURITY` (AC5, AC6). Covered.
- **D/enial of service** — narrow-format width overflow bounded with `CDB_E_OVERFLOW`; crafted disk-len out of range → `CDB_E_MALFORMED` (AC4, AC8). Covered.
- **E/levation** — compact format refuses encryption/tamper-evident (`CDB_E_UNSUPPORTED`) rather than writing an unprotected page (AC9). Covered.

Tests target `std-cwe` CWE-20 (input validation), CWE-252 (unchecked return), CWE-476 (NULL deref — pass NULL then ASSERT); OWASP A02/A08.

### Key decisions (ADRs)
- **ADR-1: One test file, one registration line.** No `src` change, no edits to existing tests, no CMake edit beyond the appended `cdb_add_test(test_cdb_page_ratchet)` (AC13). Single atomic engineer slice — test and registration are inseparable (unregistered test never runs the gate).
- **ADR-2: No testability/UB seam proposed.** All AC1–AC9 paths are reachable through the public API with crafted inputs; no seam required → FR9 not triggered. Invalid-enum default branches (FR1/AC1) reached by casting an out-of-range int to `(cdb_page_format)` within the enum's integer range; **RISK:** UBSan "load of invalid enum value" — if it fires, that exact line becomes an AC11 justified-residual (documented, not forced). Implementer must run the sanitizer build and confirm before claiming the line.
- **ADR-3: Full-format `disk_len > 4 bytes` overflow (part of AC8) is a likely justified-residual.** `payload_len > cdb_page_capacity` returns `CDB_E_OVERFLOW` first; the `!fits(disk_len, 4)` branch needs `disk_len ≥ 2³²` with `payload_len ≤ capacity`, i.e. a >4 GiB page — not feasible hermetically. Cover the four *reachable* overflows (compact `extent_pos`, `key_version`, `disk_len`, `domain_id`) and record the full-`disk_len` line per AC11 with a one-line justification; do **not** change `src` to force it. Compact-encrypted AEAD-failure returns (non-NULL key) similarly residual unless a `combolite_testing` fault hook exists — treat as residual.
- **ADR-4: Craft-then-recompute-CRC for malformation tests.** Ensures the asserted error is the structural malformation, not an incidental checksum mismatch — the oracle is the specific `cdb_status`, keeping each AC a precise behavioral probe.
- **ADR-5: AC10 ratchet semantics.** Gate requires strict improvement over baseline + no per-file regression; a small genuine residual (ADR-2/3) does not fail the gate. All locals initialized at declaration, every pointer guarded before deref (gate-friction avoidance per the idea).

### Residual / gate notes for implementer
Per-AC site names below are authoritative and already consistent with the ideation `sites:` lines — do not rename. AC11 residual list (if any) goes in the test file header comment. No src seam is to be applied without architect sign-off (gated).

### MODULE MANIFEST

```json
{"modules": [
  {"name": "test_cdb_page_ratchet", "paths": ["tests/test_cdb_page_ratchet.c", "tests/CMakeLists.txt:cdb_add_test(test_cdb_page_ratchet)"], "purpose": "New hermetic Unity test file raising src/cdb_page.c line coverage toward 100% via negative/abuse-path cases over the public cdb_page_* API — sites: test_invalid_format_sizes (AC1), test_bad_order_and_tiny_page (AC2), test_peek_marker_and_reserved (AC3), test_peek_disk_len_malformed (AC4), test_seal_null_key (AC5), test_open_null_key (AC6), test_open_encrypted_store_and_crc_padding (AC7), test_narrow_overflow_fields (AC8), test_compact_tamper_evident_refused (AC9); plus the single cdb_add_test registration line appended to tests/CMakeLists.txt (AC13). No src behavior change (AC11); no edits to existing test files.", "depends_on": []}
]}
```

Single module: this is a test-only increment with one inseparable deliverable (test source + its registration). No peer modules, so `paths` disjointness is trivially satisfied; the CMake entry is append-only per AC13.