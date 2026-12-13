# ADR-0014: JEV metrics-spine storage model — rollups + ingest seam

- **Status:** Accepted — **design pass; no code.** Decision-complete; a later implementation drive
  slices this (M0→M4). No product code or tests land in this slice.
- **Date:** 2026-12-13
- **Supersedes / Superseded by:** — (composes ADR-0010 serving layer; depends on its SV2 slice).
- **Issues:** gorovehq/db-combolite#3 (JEV metrics-spine — cross-project dependency); ADR-0010
  (async serving layer, SV2 dependency).

## Context

The **JEV framework** (a separate Python SSDLC drive/gate stack) wants `combolite` as the durable
store for its "metrics everywhere" spine (db-combolite#3). The workload shape:

- **Append-heavy, time-series-like.** One metric sample per step/phase/run; high write rate during a
  drive (bursty, many writers — "Nth concurrent agents").
- **Tagged** by `tenant`, `run-id`, `repo`, `phase`/`role` (and `step`).
- **7 rollup groups:** Cost, Latency, Quality, Churn, Reliability, Calibration, Provenance.
- **Read both ways:** rolled-up aggregates (sum/avg/p50/p95 per group / per phase / per run / per
  tenant) **and** drilled down to one specific metric.
- **First JEV increment is small:** the **Cost** group only — two meters (`tokens`, `$`) — end to end.
- JEV writes through the **combolite-serve ASYNC API**.

### Existing combolite primitives this must be weighed against (code anchors, verified in-worktree)

- **`cdb_ts` — append-oriented time-series** (`src/cdb_ts.h`): `cdb_ts_create` / `cdb_ts_series`
  (keyed by name **+ sorted tags**, `CDB_TS_MAX_TAGS = 8`, `cdb_ts.h:43,88`) / `cdb_ts_append`
  (any-order points, `:128`) / `cdb_ts_range` (`:178`). **Retention:** `cdb_ts_set_retention` /
  `cdb_ts_apply_retention` / `cdb_ts_drop_before` (`:133,139,149`). **Materialized rollups:**
  `cdb_ts_downsample_run` over `cdb_ts_downsample_spec` with per-field `CDB_TS_AGG_*`
  (SUM/AVG/MIN/MAX/COUNT/FIRST/LAST, `:153–173`). Late-point modes
  (`CDB_TS_LATE_ACCEPT/WITHIN/REJECT/HOLD`, `:38–41`). Nibblet-shared small-record storage. A point
  is `(ts, values=encoded object)` (`cdb_ts_in`, `:62`).
- **Tenancy:** `tenant_id` is a `uint32_t` on the identity and RBAC grant
  (`cdb_db.h:629`, `cdb_db_register_principal` `cdb_db.h:847`, `cdb_crypto.c:489,501`); **per-store
  crypto enclave** isolation (`cdb_db.h` `enclaves[16]`, `store_id`/domain). `topic-multi-tenancy`
  applies.
- **CMBQL** (`src/cdb_compiler.h`, spec 11.1/11.11): declarative-SQL + pipeline query + stored
  procedures (CMBP bytecode). **GROUP BY** exists (`cdb_exec.h:36,40`, `cdb_exec.c:1610`). Aggregate
  functions are **`count/sum/avg/mean/min/max` only** (`cdb_compiler.c:994–999`,
  `cdb_exec.c:1631–1638`). Exact DECIMAL aggregation: `cdb_decimal_agg` SUM/AVG/MIN/MAX
  (`src/cdb_decimal_agg.h:63–83`). **No percentile/quantile exists anywhere** in `cdb_exec.*`,
  `cdb_compiler.*`, or `cdb_decimal_agg.*` (grep-verified).
- **combolite-serve** (ADR-0010): **SV1** worker pool exists (synchronous pass-through, `cdbs_pool`).
  The **SV2** non-blocking completion API and **SV3** async I/O are **not built yet**.

### Data classification (drives later handling)

JEV metric rows (tokens, $, latency, …, tagged by tenant/run/repo/phase/role) = **confidential**
(cost/usage telemetry is tenant-sensitive, may be PII-adjacent via repo/tenant identity); carry
`tenant_id`; per-store enclave + at-rest AEAD (mbedtls). Tenant/run/repo/phase tags = **confidential**
(isolation boundary). Per-tenant volume counters = **internal/confidential** (quota/billing). No
cardholder data, no PHI.

## Decision

Adopt a **thin convention over `cdb_ts` + CMBQL** as the metrics-spine storage model (FORK A),
retain **both** raw and materialized rollups (FORK B), and sequence **combolite-serve SV2 first**,
with the metric ingest/read endpoints layered on top (FORK C). The **only** format touch in the whole
plan is an **additive percentile aggregate**, delivered feature-flagged in M2.

### FORK A — storage model: **thin convention over `cdb_ts` + CMBQL** (chosen)

Two models were evaluated against the #3 shape.

**(1) Thin convention over `cdb_ts` + CMBQL — CHOSEN.** Map `(tenant, run, phase/step, metric)` onto
existing `cdb_ts` series + tags + encoded-object point payloads, with a documented naming/tag
convention and the 7 groups as a dimension. **Zero new on-disk / wire / CMBQL format.**

- **Pro — the #3 shape *is* `cdb_ts`'s shape.** Append-heavy, time-series, tagged, retention,
  materialized rollup, small-record storage are all already built (`cdb_ts.h:88,128,139,173`; nibblet
  storage). Read-time group-by + sum/avg already exist (`cdb_exec.c:1610,1631`;
  `cdb_decimal_agg.h`). The Efficiency tenet's "compose, don't build; never roll a critical piece"
  (project tenet 1) is honored — we reuse a verified engine instead of reinventing a time-series
  store.
- **Pro — zero-format start lands M1 fast** and risk-free: no format version, no migration, no reader
  churn. The convention (series naming, tag keys, payload dimension field IDs) is **documentation**,
  not format.
- **Pro — tenant isolation is free and structural:** one `cdb_ts` store **per tenant** = one crypto
  enclave (`cdb_db.h` `enclaves[16]`). Cross-tenant reads are impossible at the store boundary, not a
  query-discipline hope.
- **Con — cardinality discipline moves into the keying convention** (addressed head-on in *Storage
  model* below): a naïve "series per `(tenant,run,phase,step,metric)`" would explode series count.
  The convention avoids this by **run-scoped series + payload dimensions**, bounded by retention.
- **Con — percentiles are not free** (neither model gets them free — see FORK B); that single
  capability is the only format touch, and it benefits both paths.

**(2) Dedicated `cdb_metrics` engine (new store type / on-disk layout) — REJECTED.** A bespoke
high-cardinality, tenant-tagged columnar rollup engine.

- **Pro:** a layout tuned for very-high-cardinality tenant rollups; independent evolution.
- **Con — large, duplicative format surface:** a new on-disk layout **+ wire format + CMBQL
  integration + its own ADR + a migration**, duplicating `cdb_ts` retention/downsample/nibblet
  storage that already exist. Violates lean-dependency/Efficiency and the no-reinvent rule.
- **Con — the justifying problem (cardinality) is solved by keying, not by a new engine.** The #3
  cardinality driver is **run-id churn**, which retention + run-scoped series bound cleanly.
- **Rejected.** Not chosen now. **Documented exit:** revisit only if *measured* series-management or
  rollup-latency budgets break the convention under real JEV load (trigger recorded in *Consequences*).

**Format impact of the recommendation:** the storage model itself is **≈ zero-format** — pure
convention over existing primitives. The one format-adjacent addition is the **percentile aggregate**
(new CMBQL opcode + new `cdb_ts` downsample agg kind + a caller-owned sketch), **additive and
feature-flagged**, scoped to M2 (see *Compatibility/format impact*).

### FORK B — rollups: **both raw (read-time) and materialized** (owner-decided; designed here)

Raw points are **retained** (`cdb_ts` retention) for read-time CMBQL aggregate drill-down **and**
hot per-group/phase/run/tenant aggregates are **precomputed** via `cdb_ts_downsample_run`. Both paths
are specified in *Rollups* with a consistency rule (materialized == read-time for the same window)
and a single shared percentile estimator so the two paths agree.

### FORK C — ingest seam: **pull combolite-serve SV2 forward first** (owner-decided; sequenced here)

The async ingest seam requires combolite-serve's **SV2 non-blocking completion API** (ADR-0010 SV2:
submit → completion handle, bounded-queue backpressure, no caller-thread blocking). **M0 delivers SV2
first**; the metric batch-write + rollup/drill-down read endpoints layer on top in M1+. This ADR
**scopes the SV2 dependency only** (non-blocking submit + completion handle + backpressure) and
**does not redesign SV2** — that is ADR-0010's own slice. The metrics drive MUST sequence M0 before
M1 and must not build M1 against an unbuilt SV2 API (Risk R1).

## Storage model

**Routing (engine vs seam).** The **engine model lives in `combolite-core`**: the `cdb_ts` series,
tags, encoded-object payload schema, CMBQL group-by, the decimal agg, the new percentile agg, and the
downsample recipes are all core concerns. The **ingest/query seam lives in `combolite-serve`**: the
batch-write endpoint, the rollup/drill-down read endpoint, per-tenant budget enforcement, and the SV2
non-blocking submit path. Core owns *how metrics are stored and aggregated*; serve owns *how JEV talks
to it, asynchronously and per-tenant-bounded*.

**Keying `(tenant, run, phase/step, metric)` — the convention.**

| dimension | mapped to | rationale |
|---|---|---|
| `tenant` | **one `cdb_ts` store per tenant** (one crypto enclave) | isolation is structural, not query-discipline (`cdb_db.h` enclaves) |
| `group` + `metric` | **series name** `g/<group>/<metric>` (e.g. `g/cost/tokens`, `g/cost/usd`) | bounded, stable, human-greppable; group is a prefix for per-group rollup |
| `run-id` | **series tag** `run=<id>` (`cdb_ts_series` tags, `cdb_ts.h:88`) | run is the lifecycle/**retention** unit — retention/`drop_before` expires a whole run cleanly; run-scoped series keeps downsample per-(run,metric) direct |
| `repo`, `role` | **series tags** `repo=…`, `role=…` | low-cardinality, filterable at series selection |
| `phase`, `step` | **payload dimension fields** in the point's encoded object (not tags) | high-churn within a run → read-time CMBQL group-by, avoids series explosion |
| meter value | payload field (DECIMAL for cost/exact; numeric for latency/quality) | exact decimal agg (`cdb_decimal_agg.h`) for money/tokens |

So a point is `ts + {phase, step, value}` appended to series `g/cost/tokens` tagged
`run=<id>, repo=<r>, role=<role>` in **tenant T's store**. Series tags ≤ 7 (`run,repo,role` now;
headroom under `CDB_TS_MAX_TAGS=8`).

**Why this bounds cardinality (the FORK A con, answered).** Live series count per tenant =
`(live runs) × (groups × metrics)`, **not** `× phases × steps × repos`. Phase/step are payload
fields; repo/role are low-cardinality tags. Run-id is the only high-churn axis and it is bounded by
**retention**: `cdb_ts_apply_retention` / `drop_before` expire a run's series once its window passes,
so live series track *retained* runs, not *all-time* runs. This is the data-minimization/expiry the
confidential classification forces (GDPR-aligned, `std-privacy`), realized by existing retention.

**7-group organization.** Groups are the series-name prefix `g/<group>/`:
`cost, latency, quality, churn, reliability, calibration, provenance`. A per-group rollup selects all
series with that prefix (within the tenant store) and aggregates; a per-metric drill-down selects one
series. Cost is `g/cost/tokens` + `g/cost/usd` (M1); the other six widen in M3 by adding metric
catalog entries + downsample recipes — **no new format**.

**Tenant isolation (security boundary).** Per-tenant store = per-tenant enclave; the serve seam
**derives `tenant_id` server-side from the authenticated principal** (`cdb_db.h:629` RBAC grant),
**never** from a client-supplied tag — a forged `tenant`/`run` tag cannot cross the store boundary
(the store is selected from server-side identity, not payload). Cross-tenant read/aggregation is a
**critical-severity leak** and gets explicit negative tests in M4.

**Per-tenant metric-volume accounting (the JEV spine needs it).** A reserved per-tenant **meta-series
`__meta/volume`** records points-written counters (updated on ingest commit). The serve ingest seam
reads it to enforce a **per-tenant volume budget** (cost-DoS / noisy-neighbor control): over budget →
**fail closed** (reject the batch with a typed quota error, don't best-effort). Hardened in M4.

## Rollups (FORK B — both paths)

**Read-time path (raw).** CMBQL over the raw series range: `GROUP BY phase` (payload field) /
`GROUP BY run` (tag) with `sum`/`avg` (existing `cdb_compiler.c:995–996`, exact for DECIMAL via
`cdb_decimal_agg`) and `p50`/`p95` (the **new** percentile agg). Drill-down = select one series,
range-scan, no group. Used for: ad-hoc queries, the trailing partial bucket, and the M1 end-to-end
(Cost group ships read-time-only, before materialization exists).

**Materialized path (hot).** `cdb_ts_downsample_run` (`cdb_ts.h:173`) materializes per-time-bucket
summaries into a sibling rollup series `r/<group>/<metric>` (bucket = `bucket_step`), per
`cdb_ts_downsample_spec.field_aggs`. Because series are **run-scoped**, a downsample over a run-series
yields per-`(run,metric)` hot rollups directly; per-group/tenant rollups aggregate the (small) set of
materialized per-metric rollup series. Used for: the hot per-group/phase/run/tenant dashboards JEV
polls repeatedly.

**Percentile handling — NEW (confirmed absent).** No percentile exists in CMBQL, exec, or the decimal
agg. M2 adds:
1. a new **CMBQL aggregate opcode** `CDB_AGG_PCT` + compiler token mapping (`p50`,`p95`,
   `percentile(x,q)`) — a CMBQL grammar/opcode addition (format-adjacent);
2. a new `cdb_ts` **downsample agg kind** `CDB_TS_AGG_PCT` so materialized buckets can carry a
   percentile;
3. a **caller-owned, no-heap percentile sketch** (`cdb_pct_agg.h`, sibling to `cdb_decimal_agg.h`): a
   **fixed-capacity streaming quantile estimator** (bounded centroids / fixed-error, zeroed-struct =
   empty, bounded memory — honors no-heap/caller-owned). The **same** sketch is used by both the
   read-time exec aggregate and the downsample path, and its serialized state is stored in the
   materialized percentile bucket so buckets **re-merge** across a query window. One estimator ⇒ the
   two paths agree by construction.

**Consistency rule (materialized == read-time).** For the same `[from, to)` window and the same agg,
the materialized result MUST equal the read-time result: sum/avg use the same exact `cdb_decimal_agg`;
percentile uses the same sketch (mergeable). **Staleness window:** the current open bucket
(`bucket_step`) is not yet materialized. **Selection rule:** a query uses **materialized for fully
sealed buckets** and **splices read-time raw for the trailing partial bucket**, so results are exact
up to `now` with a bounded (one-bucket) materialization lag. Late points (`CDB_TS_LATE_*`) that land
in a sealed bucket trigger a re-downsample of that bucket (idempotent recompute), preserving the
equality.

## Query (CMBQL shape)

- **Drill-down (one metric):** select series `g/cost/tokens` tagged `run=<id>` in tenant store →
  `cdb_ts_range` / CMBQL range; optional `GROUP BY phase` for per-phase breakdown.
- **Rollup (per group / phase / run / tenant):** CMBQL `GROUP BY` over the group's series set with
  `sum`/`avg`/`p50`/`p95`. Read-time hits raw (+ trailing bucket); the planner prefers the
  materialized `r/<group>/<metric>` rollup series for sealed historical buckets.
- Tenant scope is implicit: the store is selected server-side from identity; no CMBQL query can name
  another tenant's store (isolation).
- **Bounded query cost:** rollups over unbounded run cardinality are bounded by retention + a result
  cap (abuse case (d)); the serve read endpoint paginates.

## Ingest (combolite-serve seam, on SV2)

- **Batch-write endpoint (serve):** JEV submits a batch of `(group, metric, run, repo, role, phase,
  step, ts, value)` tuples for one tenant via the **SV2 non-blocking submit**; gets a **completion
  handle**; a pool worker (one core session each, ADR-0010) opens a tx, resolves the tenant store
  from server-side identity, upserts series (`cdb_ts_series` with tags), appends points
  (`cdb_ts_append`), updates `__meta/volume`, commits through the single-writer baton / write-set
  ring. **Backpressure** via SV2's bounded completion queue (reject/shed over capacity, not unbounded
  buffering).
- **Untrusted-input handling (fail-closed, project tenet 3 / `std-owasp-proactive` / `std-cwe`):** the
  batch payload is **untrusted** — bounded size, canonical encoding, **explicit byte order**,
  schema-validated; **reject** (typed error) on malformed/oversized input, never best-effort. Enforce
  the **per-tenant volume budget** before commit (cost-DoS).
- **Read endpoints (serve):** rollup (per group/phase/run/tenant) and drill-down (one metric), both
  non-blocking (SV2), tenant-scoped server-side, paginated, bounded cost.
- **Routing restated:** the *convention + aggregates + downsample recipes* are **combolite-core**; the
  *batch-write + read endpoints + budget enforcement + async submit* are **combolite-serve**.

## Trust boundaries (STRIDE)

New boundary: **JEV client → combolite-serve ingest/query seam → combolite-core engine.** Full
threat model is an M4 design-phase deliverable (`workflow-threat-model`); the mitigations the model
inherits:

| STRIDE | Threat at this boundary | Mitigation (design) |
|---|---|---|
| **S**poofing | forged `tenant`/`run` tag to write/read another tenant's store | tenant store derived **server-side from authenticated principal** (`cdb_db.h:629`), never from payload; auth app-side (ADR-0010) |
| **T**ampering | malformed/oversized ingest batch corrupting state | bounded, canonical-encoded, explicit byte order, schema-validated; **fail-closed reject**; AEAD at rest (mbedtls) |
| **R**epudiation | who wrote which metric | append-only `cdb_ts`; system audit series (`cdb_db.h` audit); per-tenant volume counters |
| **I**nformation disclosure | cross-tenant rollup/drill-down leak | per-store enclave isolation; server-scoped queries; cross-tenant negative tests (M4, critical-severity) |
| **D**enial of service | one tenant's high write rate degrades others; unbounded cardinality/percentile query | **per-tenant volume budget** (cost-DoS, fail-closed); SV2 bounded-queue backpressure; retention-bounded cardinality; bounded query cost + pagination; bounded no-heap sketch |
| **E**levation of privilege | client reaching core directly / outside its tenant scope | seam is the only path; RBAC grant scope (`cdb_db.h:629`); least-privilege per-tenant store |

## Compatibility / format impact (explicit)

- **Storage model (FORK A = thin convention): ZERO new on-disk / wire / CMBQL format.** It composes
  existing `cdb_ts` series/tags/payloads + CMBQL group-by + `cdb_decimal_agg`. The convention (series
  naming `g/<group>/<metric>`, tag keys `run/repo/role`, payload dimension field IDs) is
  **documentation**. M1 (Cost group end-to-end) ships with **no format change**.
- **Percentile (FORK B): the only format touch — additive, feature-flagged (M2).** A new CMBQL
  aggregate opcode `CDB_AGG_PCT` (new opcode value — additive, no change to existing opcodes), a new
  `cdb_ts` downsample agg kind `CDB_TS_AGG_PCT` (new enum value), and the materialized percentile
  bucket carrying serialized sketch state. Gated by `CDB_FEATURE_PCT_AGG`; readers without the flag
  are unaffected (existing series/aggregates unchanged). This is a CMBQL-spec addition (document in
  spec 11.x) + an ADR note — **not** a new on-disk store format.
- **No change to:** the pager/page format, the coordinator slot format (ADR-0013), the write-set ring
  (ADR-0004), the memory model (ADR-0002), or the crypto enclave layout. The dedicated-engine
  alternative *would* have required all of those — a reason it was rejected.

## Slice plan

Each slice is feature-flagged where it touches format, and **N-writer / fault-injection tested**
where it mutates state (`topic-testing` adversarial/chaos; TSan on the serve path per ADR-0010 gate 6).

- **M0 — SV2 non-blocking API (combolite-serve).** The ADR-0010 **SV2** slice: non-blocking submit +
  completion handle + bounded-queue backpressure (gate 5 async). **Dependency only** — not redesigned
  here. **Blocks M1.** [combolite-serve]
- **M1 — convention + Cost group end-to-end.** The storage convention (core doc/catalog) + serve
  **batch-write** + read-time **drill-down** and **group-by rollup** for the **Cost** group (`tokens`,
  `$`), on SV2. **Zero format change.** Flag `CDB_METRICS_SPINE`. N-writer tested (concurrent run
  ingest); fail-closed ingest validation. [combolite-core convention + combolite-serve seam]
- **M2 — materialized rollups + percentile agg.** `cdb_ts_downsample` recipes per group/run +
  `r/<group>/<metric>` rollup series; the **new percentile agg** (`CDB_AGG_PCT`, `CDB_TS_AGG_PCT`,
  `cdb_pct_agg` sketch). Flag `CDB_FEATURE_PCT_AGG` (format-touch). **Consistency test:
  materialized == read-time** for the same window; late-point re-downsample idempotency; fault +
  N-writer tested. [combolite-core]
- **M3 — widen to the other 6 groups.** Latency, Quality, Churn, Reliability, Calibration, Provenance:
  metric-catalog entries + downsample recipes. **No new format** (reuses M1/M2). [combolite-core +
  combolite-serve catalog]
- **M4 — per-tenant volume accounting + isolation hardening.** `__meta/volume` meta-series + budget
  enforcement in the serve ingest seam (fail-closed over budget); server-derived tenant scope
  verification; **cross-tenant negative tests** (critical-severity); the JEV→serve→core threat model
  (`workflow-threat-model`). [combolite-serve + combolite-core]

## Tenets

- **Efficiency.** Composes existing `cdb_ts`/CMBQL/decimal-agg (no reinvented engine; lean deps).
  Append-light; **no-heap / caller-owned** (the percentile sketch and decimal agg are caller-owned,
  zeroed-struct-is-empty, bounded). Per-tenant **bounded** (volume budget + retention-bounded series
  cardinality). The storage path is **zero-format**.
- **Speed.** High write rate via SV2 **async non-blocking** ingest + worker pool (ADR-0010);
  **materialized hot rollups** for the per-group/phase/run/tenant dashboards JEV polls; reads ride the
  core's lock-free read-mostly resolution. Performance budgets (write throughput, rollup read p95) set
  per the project Speed gate at M1/M2 — no regression.
- **Security.** Tenant isolation = **per-store crypto enclave** (separate store per tenant);
  **fail-closed** on untrusted ingest (bounded, canonical, explicit byte order, typed reject);
  **per-tenant volume budget** = cost-DoS control; tenant scope **server-derived**, never
  client-supplied; **no rolled crypto/auth** (mbedtls AEAD at rest, auth app-side, ADR-0010).

## Consequences

- **Cardinality / retention behavior.** Live series track *retained* runs, not all-time runs; run
  churn is absorbed by `cdb_ts` retention (`drop_before` expires a run cleanly). The convention's
  cardinality discipline lives in the keying (run-scoped series + payload dimensions), so an
  implementation that keys naïvely could regress it — M1 must follow the keying table. **Documented
  exit to the dedicated engine:** if measured series-management or rollup-latency budgets break under
  real JEV load, revisit FORK A (a new ADR + format + migration).
- **SV2 dependency.** The metrics-spine timeline is **gated on ADR-0010 SV2** — M1 is blocked until M0
  lands. The drive MUST sequence M0 first (Risk R1) and MUST NOT build M1 against an unbuilt SV2 API.
- **Percentile is the one additive format touch** (M2, flagged) — everything else is pure convention;
  the Cost-group first increment (M1) ships with zero format change, so JEV gets an end-to-end spine
  early and cheaply.
- **New maintenance + trust surface** in combolite-serve (ingest/read endpoints, per-tenant budget);
  its threat model (M4) and the ADR-0010 serve CI (TSan) carry it.

## References

- gorovehq/db-combolite#3 (JEV metrics-spine request). **ADR-0010** (async serving layer; SV2
  non-blocking API — the ingest-seam dependency). **ADR-0004** (write-set ring), **ADR-0002** (no-heap
  / caller-owned), **ADR-0003** (exact DECIMAL downsample/AVG rounding), **ADR-0013** (ADR shape).
- Code: `src/cdb_ts.h` (series/tags/append/retention/downsample), `src/cdb_decimal_agg.h` (exact
  sum/avg), `src/cdb_compiler.*` + `src/cdb_exec.*` (CMBQL group-by + aggregates; no percentile),
  `src/cdb_db.h:629` + `src/cdb_crypto.c` (tenant identity + enclaves). CMBQL **spec 11.1/11.11**
  (query + CMBP) — the `CDB_AGG_PCT` addition documents into 11.x at M2.
- Rules: `topic-multi-tenancy` (tenant isolation), `topic-model-serving` + `topic-token-optimization`
  (metrics/cost spine, cost-DoS), `topic-testing` (adversarial/chaos, N-writer), `std-privacy`
  (retention/minimization), `workflow-threat-model` (M4 boundary), `std-owasp-proactive` + `std-cwe`
  (fail-closed untrusted ingest), `topic-deterministic-gates` (the per-slice gates).
