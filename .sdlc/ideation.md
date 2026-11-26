Enough context. Producing the spec.

---

# Requirements Spec — cdb_vec.c Coverage Ratchet (combolite-core #18)

## 1. Problem & business outcome
`src/cdb_vec.c` (vector collections, ~4.7k LOC) is a cold spot under the JEV cpp line-coverage gate. Repo sits at an interim §4 waiver floor (`line_min = 50`, real ~54%) tracked by issue **#18**, expiring 2027-02-12; master §4 mandates 90%. Error/edge/branch paths in `cdb_vec.c` (settings decode corruption, `coll_get`/`vec_create` argument & state rejection, measure/element edge arithmetic, graph-record ordering) are largely unexercised.

**Outcome (measurable):** raise `src/cdb_vec.c` **C line coverage toward 100%** via new targeted Unity tests, moving the whole-repo ratchet upward without regression — incremental progress retiring the #18 waiver. Success = measured per-file line-coverage delta for `cdb_vec.c` is strictly positive and the repo coverage gate stays green.

## 2. Scope & non-goals
**In scope**
- One NEW hermetic Unity test file `tests/test_cdb_vec_ratchet.c`, registered by a single `cdb_add_test(test_cdb_vec_ratchet)` line.
- Tests that drive remaining **error / edge / branch** paths of `cdb_vec.c`, including explicit negative / abuse-path cases (NULL, negative, corrupt, out-of-range, state-violation inputs).

**Non-goals (explicit)**
- **No `src/` behavior change.** The only permitted src edit is a genuine testability / undefined-behavior seam — if required, it MUST be called out (see AC8) and must be behavior-preserving. Default: zero src diff.
- No edits to `tests/CMakeLists.txt` beyond the single `cdb_add_test` registration line.
- No new coverage obligation for files other than `cdb_vec.c`.
- No change to the coverage floor/waiver (`.jev/coverage.toml`), the behavioural suite (`test_vec.c`), or the existing `test_vec_cov.c`.
- Not chasing 100% if a line is only reachable via real I/O-fault injection better left to the fault suites — such residue is listed as an open item, not forced.

## 3. Stakeholders & users
- **Consumers:** combolite-core maintainers; the JEV SSDLC coverage/ratchet gate (automated verifier).
- **Author/owner:** johnannis@fablabfortsmith.org (delegated agent authored).
- **Sign-off:** reviewing engineer + the gate verdict on PR referencing #18.

## 4. Functional requirements
1. **FR1** — Add `tests/test_cdb_vec_ratchet.c`, hermetic (in-memory faultenv/pager as in `test_vec_cov.c`; no real network, filesystem, wall-clock, or shared mutable global leakage), matching existing style and building clean under the project's strict warnings.
2. **FR2** — Register it with exactly one `cdb_add_test(test_cdb_vec_ratchet)` line in `tests/CMakeLists.txt` under the #18 ratchet section; no other CMake change.
3. **FR3** — Cover settings/decode corruption paths (`decode_settings`, `get_int`, `get_text`, `measure_fits`, `vector_bytes` default).
4. **FR4** — Cover `coll_get` / `vec_create_in` / `vec_describe_in` argument-, state-, and not-found/unsupported/corrupt rejection paths.
5. **FR5** — Cover element/measure edge arithmetic (`half_to_float` subnormal/inf/NaN, `popcount8`, `distance` per-measure branches incl. zero-vector, `vector_of` NaN/inf & shape rejection).
6. **FR6** — Cover block & graph record edge/branch logic reachable without fault injection (`block_read` corruption guards, `rec_offer` dedup/drop ordering, `rec_remove`, `meta_live` underflow, `ep_next`/`ep_get` bad-kind corruption).
7. **FR7** — Every negative/abuse path passes NULL/invalid input then ASSERTs the returned `cdb_status` (no crash, fail-closed, typed error).
8. **FR8** — Gate-hygiene: every local initialized at declaration; every pointer guarded before deref; no new warnings.
9. **FR9** — If (and only if) a testability/UB seam in `src/` is unavoidable, it is explicitly documented in the PR/commit body with justification and is behavior-preserving.

## 5. Acceptance criteria
AC1: `src/cdb_vec.c` per-file C line coverage, measured by the project's coverage tooling, is strictly greater after the change than the pre-change baseline on the same commit base.
AC2: The full test suite (incl. `test_cdb_vec_ratchet`) passes and the repo cpp line-coverage gate returns PASS (no regression vs. `.jev/coverage.toml` floor).
AC3: `tests/test_cdb_vec_ratchet.c` exists, is hermetic (no real network/FS/clock; deterministic across repeated runs), and compiles with zero warnings under the project's strict flags.
AC4: `tests/CMakeLists.txt` diff is exactly one added `cdb_add_test(test_cdb_vec_ratchet)` line and nothing else.
AC5: decode/settings corruption behavior — malformed settings (bad/missing elem, dims, measure, norms, mismatched measure/elem, bad graph/changes fields) return `CDB_E_CORRUPT`; `vector_bytes` for an unknown element type yields 0.
    sites: test_cdb_vec_ratchet_decode_corrupt
    tests: tests/test_cdb_vec_ratchet.c::test_cdb_vec_ratchet_decode_corrupt
AC6: open/create/describe rejection behavior — non-vector store → `CDB_E_INVALID_ARG`; dropped store → `CDB_E_NOT_FOUND`; missing vec_buffers / graph-without-vec_work → `CDB_E_UNSUPPORTED`; `vector_len==0` / zero block-slots → `CDB_E_CORRUPT`; in-tx/failed → `CDB_E_STATE`; NULL/out-of-range `cfg` fields → `CDB_E_INVALID_ARG`; duplicate name → `CDB_E_EXISTS`; one-vector-won't-fit → `CDB_E_OVERFLOW`, each asserted on the returned status.
    sites: test_cdb_vec_ratchet_open_create_reject
    tests: tests/test_cdb_vec_ratchet.c::test_cdb_vec_ratchet_open_create_reject
AC7: element/measure edge behavior — `half_to_float` on subnormal, infinity and NaN half-floats; `distance` for cosine/dot/euclidean/hamming including a zero-vector (returns the documented 1.0); `vector_of` rejects NULL input, non-canonical encoding, wrong type/dims/len, and NaN/inf elements with `CDB_E_INVALID_ARG`.
    sites: test_cdb_vec_ratchet_elem_measure_edges
    tests: tests/test_cdb_vec_ratchet.c::test_cdb_vec_ratchet_elem_measure_edges
AC8: block/graph record edge behavior — `block_read` corruption guards, `rec_offer` dedup + ordered-insert + drop-on-full, `rec_remove` present/absent, `meta_live` underflow → `CDB_E_CORRUPT`, and `ep_next`/`ep_get` bad-kind → `CDB_E_CORRUPT`, each asserted on return value/state.
    sites: test_cdb_vec_ratchet_block_graph_edges
    tests: tests/test_cdb_vec_ratchet.c::test_cdb_vec_ratchet_block_graph_edges
AC9: Explicit negative/abuse-path tests are present (NULL-then-assert-status cases per FR7), and no test asserts on a value read through an unguarded pointer.
    sites: test_cdb_vec_ratchet_abuse_paths
    tests: tests/test_cdb_vec_ratchet.c::test_cdb_vec_ratchet_abuse_paths
AC10: If any `src/` change exists in the diff, the PR/commit body contains an explicit "testability/UB seam" justification and the change is behavior-preserving; if no justification is present, the `src/` diff MUST be empty.

## 6. Data classification
- **Test vectors / embeddings / model identifiers:** synthetic, in-test fixtures only → **public / internal** (non-sensitive). No real embeddings, no production data.
- **Database file bytes under test:** in-memory faultenv arena, ephemeral → **internal**.
- No PII / PHI / cardholder / restricted data touched. Master §5 redaction/retention impose no obligations here (no real personal data; no production data in tests — satisfied by construction).

## 7. Security, privacy & compliance requirements
- **Abuse/misuse cases are first-class** (FR7/AC9): the tests themselves are the adversarial/negative-path proof for `cdb_vec.c`'s untrusted-input boundaries (corrupt on-disk settings, malformed vector encodings) — fail-closed, typed-error assertions (master §4 abuse-path mandate, `std-cwe` CWE-20/CWE-476).
- **Trust boundary to note for design/threat-model (surfaced, not modeled here):** `decode_settings` / `block_read` / `rec_get` parse **persisted, attacker-influenceable bytes** → they are an untrusted-input→parser boundary; these tests assert the parsers reject corruption rather than deref/UB. No new boundary is introduced.
- **No secrets** in test code or fixtures; **no network egress**; deterministic/hermetic (master §1, `topic-testing`).
- **Compliance:** advances the time-boxed §4 coverage waiver (#18) toward the 90% mandate; no regulatory regime (GDPR/HIPAA/PCI) in play. Traceability: this spec's AC ids → tests → gate verdict, PR references #18.

## 8. Assumptions, risks & open questions
- **ASSUMPTION** — the coverage gate measures per-file line coverage and can show `cdb_vec.c` baseline vs. post delta (AC1). *Needs confirmation of the exact tooling/command before AC1 is checkable.* **[decide before design]**
- **ASSUMPTION** — the in-memory faultenv/pager harness in `test_vec_cov.c` is sufficient to reach the targeted paths without real I/O; functions reachable only via I/O-fault injection are out of scope residue (§2).
- **ASSUMPTION** — static-file functions (`decode_settings`, `rec_offer`, `half_to_float`, etc.) are exercisable only through public entry points (`cdb_vec_create`/`_open`/`_describe`/search/insert) unless a seam exists; if a target line is unreachable through the public API, it becomes an open item (not an AC8 src edit without justification).
- **RISK (low)** — chasing the last unreachable lines tempts an unjustified src seam; mitigated by AC10 (empty src diff unless justified).
- **RISK (low)** — flaky/non-deterministic distance assertions from float ordering; mitigated by exact arithmetic / deterministic fixtures (AC3).
- **OPEN QUESTION** — is there a numeric per-file coverage target for `cdb_vec.c` this increment must hit, or is "strictly-increasing" (AC1) sufficient for this ratchet step? **[needs a decision]**
- **OPEN QUESTION** — confirm the test id / nodeid convention the behavioral gate expects for Unity/ctest tests (ctest name vs. Unity function) so AC5–AC9 `tests:` lines resolve to the real identifiers.