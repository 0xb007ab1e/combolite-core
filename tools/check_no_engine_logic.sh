#!/usr/bin/env bash
# ADR-0017 F0 no-engine-logic gate (fail-closed).
#
# The facade src/cdb_db_facade.c must stay a THIN pass-through: allocation,
# arg-mapping, and calls into the EXISTING engine entry points only. It must NOT
# grow a parallel engine path.
#
# F1 (ADR-0018) adds the compiled-query pass-throughs: the facade now drives
# cdb_compile_query + cdb_exec_open/next/close (and names the cdb_exec_row /
# cdb_exec_cursor / cdb_eval_param types to marshal them). The gate is
# STRENGTHENED, not weakened: the blanket cdb_exec_/cdb_compile/cdb_eval_ bans are
# replaced by an allow-list of exactly those primitives, while every real engine
# operation stays forbidden - the bundled cdb_db_query entry, the evaluation
# functions (cdb_eval_expr/predicate/compare/ctx/make/...), the exec helpers
# (mock scan, row get/copy), table DDL/DML, and all data-mutation / enclave /
# blob / crdt / reconcile / trigger surface. Mirrored in tests/test_facade_opaque.c.
set -euo pipefail
IFS=$'\n\t'

root="$(cd "$(dirname "$0")/.." && pwd)"
facade="$root/src/cdb_db_facade.c"

if [[ ! -f "$facade" ]]; then
  echo "no-engine-logic FAIL: facade not found: $facade" >&2
  exit 1
fi

forbidden=(
  # The bundled text-query entry: the facade drives the primitives instead.
  'cdb_db_query'
  # Evaluation functions (the cdb_eval_param TYPE is allowed; these are not).
  'cdb_eval_expr' 'cdb_eval_predicate' 'cdb_eval_compare' 'cdb_eval_resolve'
  'cdb_eval_ctx_' 'cdb_eval_make_' 'cdb_eval_is_'
  # Non-primitive exec helpers (the cdb_exec_row/_cursor TYPES are allowed).
  'cdb_exec_set_mock_scan' 'cdb_exec_row_get_field' 'cdb_exec_row_copy'
  # Compile of stored procedures (text query only is allowed).
  'cdb_compile_proc'
  # Table DDL/DML (cdb_table_buffers_size provisioning is allowed; these are not).
  'cdb_table_create' 'cdb_table_insert' 'cdb_table_column'
  # Data-mutation / schema / enclave / blob / crdt / reconcile / trigger surface.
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

# Positive: it DOES drive the allowed pass-through entry points, including the F1
# compiled-query primitives (compile text + open/next/close the cursor).
for tok in 'cdb_db_open' 'cdb_db_close' 'cdb_tx_begin' 'cdb_tx_commit' 'cdb_tx_abort' \
           'cdb_compile_query' 'cdb_exec_open' 'cdb_exec_next' 'cdb_exec_close'; do
  if ! grep -qF "$tok" "$facade"; then
    echo "no-engine-logic FAIL: expected pass-through missing: $tok" >&2
    fail=1
  fi
done

if [[ "$fail" -ne 0 ]]; then
  exit 1
fi
echo "no-engine-logic OK: $facade"
