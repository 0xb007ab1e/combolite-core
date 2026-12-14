# ADR-0015: Metrics-spine M1 engine model — the `cdb_metrics` Cost convention over `cdb_ts`

- **Status:** Accepted
- **Date:** 2026-12-13
- **Supersedes / Superseded by:** — (refines ADR-0014 FORK A at the implementation level; does not alter it)

## Context

ADR-0014 chose **FORK A** for the JEV metrics spine: a *thin documented convention* over the
existing, verified `cdb_ts` time-series engine + CMBQL + `cdb_decimal_agg`, with **zero new
on-disk / wire / CMBQL format**. ADR-0014 fixed the *keying convention* (§Storage model) and the
*slice plan* but deliberately left the concrete M1 engine-model decisions — the module shape, the
field-ID layout, the read path, the tenancy seam, the defaults, and the chaos lever — to the M1
design pass. This ADR records those M1 decisions so a future contributor does not re-derive them,
and so the "compose, never invent" guardrail is enforceable at the code boundary.

Scope of this record: **combolite-core only**, **Cost group only** (two meters: `tokens`, `usd`),
**record + read**. It explicitly does **not** touch combolite-serve, the SV2 ingest endpoint
(M0/M1-serve), the percentile aggregate or materialized downsample rollups (M2), the other six
metric groups (M3), or per-tenant volume/budget enforcement (M4).

Forces at play (ADR-0010/0014 + the three project tenets):
- **Efficiency** — no-heap-in-core, caller-owned bounded buffers, lean composition, no new primitive.
- **Speed** — read path must not add avoidable planner weight; cardinality must stay bounded
  (`runs × metrics`), never grow with high-churn phase/step.
- **Security** — fail-closed on every untrusted boundary input; exact DECIMAL (money-adjacent
  integrity); structural tenant isolation that a spoofed tag cannot defeat.

Verified code anchors (in-worktree): `cdb_ts.h` (`cdb_ts_series` with sorted tags + `cdb_ts_def`,
`cdb_ts_append`, `cdb_ts_range`, `cdb_ts_list`), `cdb_decimal_agg.h` (`_reset`/`_add`/`_sum`, exact
sign-magnitude accumulator, fail-closed `CDB_E_OVERFLOW`), `cdb_value` writer/reader
(`cdb_value_writer_init`/`_begin_object`/`_field`/`_write_decimal`/`_write_string`/`_end_object`,
`cdb_value_read`/`cdb_value_object_get`), typed errors `CDB_E_INVALID_ARG` /
`CDB_E_BUFFER_TOO_SMALL` / `CDB_E_STATE`.

### Data model (the schema the design judge needs)

A **Cost sample** is a point `{ts, {phase, step, value:DECIMAL}}` appended to series
`"g/cost/<metric>"` tagged `{run=<id>, repo=<r>, role=<role>}` (sorted by key) in **tenant T's
`cdb_ts` store**. The `(metric × run × repo × role)` tuple **selects a series**; `phase` and `step`
live **in the point payload**, not in the key. A **read** is a range-scan of one series (drill-down)
or of a run-set (by-run), reduced by an exact `cdb_decimal_agg` sum, grouped by the `phase` payload
field (by-phase) or the `run` tag (by-run). Data classification: Cost samples are **Confidential**
(tenant cost/usage telemetry, PII-adjacent via repo/role identity); at-rest AEAD and store-level
crypto enclave are engine-provided (mbedtls); values are never logged.

Convention constants (one source of truth, header `#define`s, greppable):

| Constant | Value |
|---|---|
| Series-name format | `"g/cost/%s"` → `g/cost/tokens`, `g/cost/usd` |
| Group prefix | `g/cost/` |
| Tag keys (sorted) | `repo`, `role`, `run` |
| Payload field IDs (strictly increasing) | `phase = 1`, `step = 2`, `value = 3` |
| Field types | `phase`: STRING, `step`: STRING, `value`: DECIMAL |
| Series `def` defaults | precision `CDB_TS_SECONDS`, window `0` (one hour), late mode inherited from store |

## Decision

### D1 — a core-side `cdb_metrics.{h,c}` layer that *composes* the engine (chosen)

Implement the convention as a small, white-box core module `cdb_metrics.{h,c}` behind the
`CDB_METRICS_SPINE` flag, composing `cdb_ts` + `cdb_decimal_agg` + `cdb_value` only. It takes an
already-opened `cdb_db` + Cost store id from the caller.

- *Rejected — put the convention in combolite-serve:* leaks the keying/encoding/field-ID layout into
  the transport layer, forces it to be re-expressed for every M3 group, and makes the convention
  untestable in core without the serve stack — violating functional-core / imperative-shell and the
  ADR-0012 direct-consumption model. The convention is a *storage* concern; it belongs in core.
- *Rejected — a general `cdb_metrics` facade for all seven groups now:* gold-plating (`topic-anti-
  patterns`). M1 is Cost-only; the group enum and series-name builder are the only generalization
  points, and they are already prefix-shaped (`g/<group>/`) so M3 extends without rework.

*Consequence:* the convention is unit-testable against a bare `cdb_ts` store (test harness stands in
for the serve seam); M3 adds groups by extending the metric enum + name table, not by new storage.

### D2 — series name `g/cost/<metric>`; metric in the **name**, group as a **prefix** (chosen)

The series key's **name** carries both the group and the meter: `g/cost/tokens`, `g/cost/usd`.

- *Rejected — a flat metric name (`cost_tokens`):* loses the structured `g/<group>/` prefix that M2
  materialized rollups select on by name-prefix; reintroducing structure later is a format-visible
  change to live keys.
- *Rejected — metric as a tag (`metric=tokens`) on one `g/cost` series:* collapses both meters into
  a single series, so a by-phase read over tokens would have to scan and discard `usd` points, and
  the clean `series count = runs × metrics` identity (D3's cardinality guarantee) no longer holds.

*Consequence:* two series per `(run,repo,role)` tuple; per-group rollup-by-prefix is available to M2
with no change to this slice.

### D3 — `phase` and `step` are **payload fields**, never tags (chosen — the cardinality decision)

High-churn dimensions (`phase`, `step`) live in the point payload; only the low-cardinality,
retention-unit dimensions (`run`, `repo`, `role`) are tags.

- *Rejected — `phase`/`step` as series tags:* live series per tenant would be
  `runs × metrics × phases × steps`, a series explosion that is unbounded in the number of pipeline
  phases/steps a run emits — directly against the Speed/Efficiency tenets and the ADR-0014
  cardinality intent. This is the mis-design AC5 gates against.

*Consequence:* the live series count is `runs × metrics` (bounded; run churn is bounded by `cdb_ts`
retention). The by-phase read must therefore **GROUP BY the payload field at read time** (D6), which
is cheap over a single bounded series.

### D4 — `value` is a **DECIMAL** aggregated via `cdb_decimal_agg`; no float anywhere (chosen)

The `value` field is encoded as DECIMAL (scale + shortest big-endian two's-complement unscaled
integer); all aggregation runs through `cdb_decimal_agg`.

- *Rejected — `f64` value + `double` sum:* loses cents on the canonical money case (0.10 + 0.20) and
  on repeated small-cent accumulation — a financial-integrity defect for cost/token meters
  (`topic-numeric-correctness`, ADR-0003).
- *Rejected — integer minor-units only (no scale):* forces a fixed currency precision into the
  convention and cannot represent token/fractional-unit meters uniformly; the engine already carries
  exact scaled DECIMAL and `cdb_decimal_agg` is verified for it, so minor-units adds a constraint for
  no gain.

*Consequence:* AC2/AC6 assert byte-exact decimal output equal to the `cdb_decimal_agg` reference,
not an epsilon compare.

### D5 — compose only; **zero new on-disk / wire / CMBQL format** (chosen — FORK A guardrail at code)

No new record layout, page type, wire message, or CMBQL opcode. The point is an ordinary `cdb_value`
encoded object; the series is an ordinary `cdb_ts` series.

- *Rejected — a bespoke cost-record layout:* this *is* the ADR-0014 rejected FORK A engine
  re-entering through the back door — a new on-disk format means a format-version bump, re-running
  the crash-safety/fuzz battery, and a migration path. If a record layout appears in implementation,
  STOP and escalate (it reopens FORK A).

*Consequence:* AC9 verifies no pager/wire/opcode enum is touched; the slice is purely additive source.

### D6 — read path: direct `cdb_ts_range` + `cdb_decimal_agg` for the aggregates; CMBQL is equivalent, not mandatory (chosen)

`cost_sum_by_phase` / `cost_sum_by_run` range-scan the selected series with `cdb_ts_range`, decode
each point's `value` with `cdb_value_object_get`, and fold into a per-group `cdb_decimal_agg`
accumulator keyed by the phase payload (by-phase) or run tag (by-run). This resolves the ideation's
open question: the CMBQL `GROUP BY`+`sum` planner is the *equivalent* path, used for cross-check, not
required for the M1 read.

- *Rejected — mandate the CMBQL planner for the simple single-series by-phase scan:* adds planner /
  compile weight with no new correctness; the oracle is exact-decimal + correct grouping, which the
  direct scan satisfies, and the direct path keeps the read in the functional core. CMBQL exactness
  over DECIMAL (via `cdb_decimal_agg`, `cdb_compiler.c`) is retained as the validation reference.

*Consequence:* the read stays no-heap (caller-owned accumulator + result buffer), bounded by the
number of distinct phases/runs the caller sizes for; too-small → `CDB_E_BUFFER_TOO_SMALL`.

### D7 — **structural tenancy**: the store is the tenant boundary, passed in; tenant is never read from a tag/payload (chosen)

`cdb_metrics` takes `(db, store)` from the caller; selection of the tenant store is the serve seam's
duty (M1-serve/M4). The module contains no path that derives a tenant from any tag or payload field.

- *Rejected — a `tenant`/`run` tag (or payload field) that selects the store:* a client-spoofable tag
  could then cross the enclave boundary — a Spoofing → Elevation-of-Privilege path. Making the store
  a parameter makes cross-tenant selection *structurally unrepresentable* in this module (the
  strongest form of the control).

*Consequence:* tags select a series **within one tenant store only**; the JEV→serve→core trust
boundary and server-derived tenant scope are owned by the serve seam / M4 threat model, and this
slice creates no path that undermines them.

### D8 — ship `by_run` now (run-set selector is pure-core); `by_phase` + `scan` are the M1 gate (chosen)

Resolving the ideation open question: `cost_sum_by_run` takes a caller-supplied **array of run tag
values**, selects each `(metric, run, repo, role)` series, and merges per-run accumulators — all
expressible in core with no serve dependency — so it ships in M1.

- *Rejected — defer `by_run` to M1-serve/M3:* the run-set is caller-supplied data, not a server-side
  tenant/run discovery that would need the serve layer, so there is no architectural reason to defer;
  deferring would split a cohesive read API across milestones for no benefit.

*Consequence:* three reads ship: `cost_sum_by_phase` (required gate), `cost_sum_by_run`,
`cost_scan` (drill-down / trailing-partial-bucket). `by_phase` + `scan` remain the hard M1 gate.

### D9 — caller-owned work + result buffers with `*_work_size()` helpers (chosen)

All scratch (the value encode buffer, the range read buffer, the decimal accumulators, the result
rows) is caller-owned; the module exposes `cdb_metrics_*_work_size()`-style helpers so the caller can
size bounded buffers.

- *Rejected — module-allocated scratch / a heap arena:* violates no-heap-in-core (ADR-0002) and the
  Efficiency tenet; makes the module unusable on the microcontroller floor.

*Consequence:* every entry point is bounded and fail-closed on an undersized buffer (`CDB_E_BUFFER_
TOO_SMALL`), ASan-clean with no partial emit.

### D10 — pin the series `cdb_ts_def` defaults as convention constants (chosen)

Precision (`CDB_TS_SECONDS`), window (`0` = one hour), change-of-value (off), and field types are
fixed as header `#define`s / a static `def` builder, not per-call parameters.

- *Rejected — leave def params per-call:* invites convention drift across callers and makes the
  schema non-greppable; a Cost series must be byte-identically shaped wherever it is created.

*Consequence:* `cdb_metrics_record_cost` get-or-creates a series with a fixed, documented `def`; an
existing series is reused as-is (`cdb_ts_series` semantics).

### D11 — a build-flag chaos lever proves the convention tests go red (chosen)

A `CDB_METRICS_CHAOS` compile flag mis-encodes the `value` field (or swaps a payload field for a tag)
so AC2/AC4/AC5 **fail** under the lever and **pass** without it.

- *Rejected — assert the convention only on the happy path:* a guard never seen to go red is unproven
  (`topic-testing`, project tenet 4); the lever is the red→green replay that proves the tests
  exercise the convention and exactness, not a proxy.

*Consequence:* the slice ships its own fail-closed proof; a regression that silently breaks the
convention is caught.

## Consequences

- **Easier:** JEV gets an exact, bounded-cardinality cost spine end-to-end on the verified engine
  with zero format risk; M2/M3 extend by name-prefix + metric-enum, not new storage; the convention
  is one greppable source of truth.
- **Harder / trade-offs:** by-phase/by-run reduce at read time (the price of the cardinality
  guarantee); callers must size bounded work buffers (the price of no-heap). Both are deliberate and
  gated (AC5/AC7).
- **Follow-ups (out of this slice, surfaced):** percentile + materialized `r/<group>/<metric>`
  rollups (M2), the remaining six groups (M3), `__meta/volume` + budget enforcement and the full
  JEV→serve→core STRIDE model (M4). The run-scoped keying this slice establishes is the precondition
  for `cdb_ts` run-level retention/minimization (`std-privacy`), exercised in a later milestone.
- **Guardrail:** if implementation finds itself inventing a record layout (D5) or a tenant-from-tag
  path (D7), that is a STOP-and-escalate signal — it reopens a rejected decision.

## References

- ADR-0014 (JEV metrics-spine storage model, FORK A), ADR-0002 (no-heap / caller-owned memory),
  ADR-0003 (exact DECIMAL aggregation + rounding), ADR-0010/0012 (serving layer / dual-build +
  direct consumption).
- Code: `src/cdb_ts.h`, `src/cdb_decimal_agg.h`, `src/cdb_value` (writer/reader),
  `src/cdb_compiler.c` (CMBQL DECIMAL sum).
- Spec: `.sdlc/ideation.md` (M1 ENGINE-MODEL requirements), `.sdlc/design.md` (this slice's design).
