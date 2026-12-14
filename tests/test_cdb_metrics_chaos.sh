#!/usr/bin/env bash
# Chaos red->green proof for the metrics-spine Cost convention (ADR-0015 D11, AC8).
#
# The GREEN half is the ordinary in-suite test: `test_cdb_metrics` passes in the
# default (chaos OFF) ctest build. This script proves the RED half: a dedicated
# -DCDB_METRICS_CHAOS=ON build makes cdb_metrics_record_cost mis-encode the
# DECIMAL value (scale shifted), so the exactness/convention assertions in
# test_cdb_metrics FAIL. If they still passed, the tests would not actually be
# exercising the convention — so a non-failing ON build is itself a failure here.
#
# Hermetic: its own temp build dir (sanitizers inherited from the debug preset's
# CDB_SANITIZE default), fixed inputs, no network. Mirrors tests/test_perf_gate.sh.
set -euo pipefail
IFS=$'\n\t'

src="${CDB_METRICS_SOURCE_DIR:-}"
if [ -z "$src" ]; then
    src="$(git -C "$(dirname "$0")" rev-parse --show-toplevel 2>/dev/null \
        || echo "$(cd "$(dirname "$0")/.." && pwd)")"
fi

work="$(mktemp -d)"
bd="$work/build"
trap 'rm -rf "$work"' EXIT

rc_of() { set +e; "$@" >/dev/null 2>&1; local r=$?; set -e; echo "$r"; }

echo "# configuring + building the CHAOS (-DCDB_METRICS_CHAOS=ON) variant"
cmake -S "$src" -B "$bd" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCDB_BUILD_TESTS=ON \
    -DCDB_SANITIZE=ON \
    -DCDB_METRICS_CHAOS=ON >/dev/null

cmake --build "$bd" --target test_cdb_metrics >/dev/null

bin="$bd/tests/test_cdb_metrics"
[ -x "$bin" ] || { echo "FAIL - chaos test binary missing after build" >&2; exit 1; }

echo "# running test_cdb_metrics against the chaos build (expect it to FAIL red)"
red="$(rc_of "$bin")"
if [ "$red" -ne 0 ]; then
    echo "ok   - chaos lever makes the convention/exactness tests FAIL (red proven)"
    echo "ALL metrics chaos red->green checks passed"
    exit 0
fi
echo "FAIL - chaos build still passed test_cdb_metrics: the tests do not exercise the convention" >&2
exit 1
