#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The command line on Linux, the way Benchy runs it: no terminal, no display, stdin from
# /dev/null, the exit code read from the process.
#
#   bash packaging/checks/cli-smoke.sh <Syntheon or AppImage> <schema.json> devhooks
#   bash packaging/checks/cli-smoke.sh Syntheon-x.y.z-x86_64.AppImage <schema.json> packaged
#
# devhooks: SYNTHEON_SMOKE=1 (stubs at a fast time scale, a throwaway history), real CPU and RAM.
# packaged: a packaged build reads no environment variable, so only -V, -l and one short real
#           sub-test (CPU integer) run, with --no-history.
set -euo pipefail
exe=$(realpath "$1") schema=$(realpath "$2") mode=${3:-devhooks}
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
unset DISPLAY WAYLAND_DISPLAY
export QT_QPA_PLATFORM=offscreen APPIMAGE_EXTRACT_AND_RUN=1
if [ "$mode" = devhooks ]; then export SYNTHEON_SMOKE=1; else unset SYNTHEON_SMOKE; fi

run() {  # run <expected exit code> <args...>
  local want=$1; shift
  set +e
  timeout 300 "$exe" "$@" < /dev/null > "$work/out.txt" 2> "$work/err.txt"
  local got=$?
  set -e
  echo "== Syntheon $* -> exit $got"
  head -n 20 "$work/out.txt" | sed 's/^/   /'
  tail -n 20 "$work/err.txt" | sed 's/^/   (err) /'
  [ "$got" -eq "$want" ] || { echo "::error::Syntheon $* exited $got, expected $want"; exit 1; }
}

run 0 -V
run 0 -h
run 2 -c -t bogus
run 2 -t cpu
run 0 -l
if [ "$mode" = devhooks ]; then
  run 0 -c -t cpu ram -j -o "$work/out.json" -q
else
  run 0 -c -t cpu -s cpu.int -n -j -o "$work/out.json" -q
fi
test -s "$work/out.json" || { echo "::error::the run wrote no JSON file"; exit 1; }
python3 -m pip install --quiet jsonschema
python3 "$here/validate-result-json.py" "$schema" "$repo/docs/schema/sample-1.0.json" "$work/out.json"
