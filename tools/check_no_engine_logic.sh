#!/usr/bin/env bash
# ADR-0017 F0 no-engine-logic gate (fail-closed).
#
# The facade src/cdb_db_facade.c must stay a THIN pass-through: allocation,
# arg-mapping, and calls into the EXISTING cdb_db_*/cdb_tx_* entry points only.
# It must NOT grow a parallel engine path (query/exec/compile/catalog/enclave/
# blob/crdt/reconcile/trigger/...). This greps the facade .c for those forbidden
# operational symbols and exits non-zero on any hit. Mirrored in-process by
# tests/test_facade_opaque.c.
set -euo pipefail
IFS=$'\n\t'

root="$(cd "$(dirname "$0")/.." && pwd)"
facade="$root/src/cdb_db_facade.c"

if [[ ! -f "$facade" ]]; then
  echo "no-engine-logic FAIL: facade not found: $facade" >&2
  exit 1
fi

forbidden=(
  'cdb_db_query' 'cdb_exec_' 'cdb_compile' 'cdb_eval_'
  'cdb_db_create_store' 'cdb_db_add_schema' 'cdb_db_blob_'
  'cdb_open_enclave' 'cdb_db_open_enclave' 'cdb_db_rotate_'
  'cdb_db_trigger_' 'cdb_db_crdt_' 'cdb_db_reconcile'
  'cdb_db_compact' 'cdb_db_scrub' 'cdb_tx_put'
)

fail=0
for tok in "${forbidden[@]}"; do
  if grep -qF "$tok" "$facade"; then
    echo "no-engine-logic FAIL: forbidden engine symbol present: $tok" >&2
    fail=1
  fi
done

# Positive: it DOES drive the allowed pass-through entry points.
for tok in 'cdb_db_open' 'cdb_db_close' 'cdb_tx_begin' 'cdb_tx_commit' 'cdb_tx_abort'; do
  if ! grep -qF "$tok" "$facade"; then
    echo "no-engine-logic FAIL: expected pass-through missing: $tok" >&2
    fail=1
  fi
done

if [[ "$fail" -ne 0 ]]; then
  exit 1
fi
echo "no-engine-logic OK: $facade"
