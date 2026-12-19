#!/usr/bin/env bash
# Run the Rust host tests in receiver modes and keep their deterministic traces.
# Usage: host_modes.sh TRACE_ROOT MODE... [-- CARGO_TEST_ARGS...]
# Modes: default, lab (the Lab board) and rx-only. Each writes TRACE_ROOT/MODE.
set -euo pipefail
cd "$(dirname "$0")/.."
root=${1:?trace root}
shift
modes=()
while (($#)) && [[ $1 != -- ]]; do modes+=("$1"); shift; done
[[ ${1:-} == -- ]] && shift
# The host build only checks that a Lab board is set. Use the reference board:
# the first Lab board enabled for release, else the first Lab board.
lab_board=$(python3 -c 'import json; b=[b for b in json.load(open("images.json"))["boards"] if "lab" in b["contract"]["profiles"]]; b.sort(key=lambda x: x["releaseEnabled"] is not True); print(b[0]["id"] if b else "")')
[[ $lab_board =~ ^[a-z0-9-]+$ ]] || { echo "Expected a Lab board, got '$lab_board'" >&2; exit 2; }
rx_config=$(mktemp "${TMPDIR:-/tmp}/rx-only.XXXXXXXX")
trap 'rm -f "$rx_config"' EXIT
printf '%s\n' CONFIG_LP_RX_ONLY=y > "$rx_config"
for mode in "${modes[@]}"; do
  case $mode in
    default) env=() ;;
    lab) env=(LP_LAB_BOARD="$lab_board") ;;
    rx-only) env=(LP_SDKCONFIG="$rx_config") ;;
    *) echo "Unknown mode $mode" >&2; exit 2 ;;
  esac
  env LP_TEST_TRACE_DIR="$root/$mode" "${env[@]}" cargo test --locked --features firmware "$@"
done
