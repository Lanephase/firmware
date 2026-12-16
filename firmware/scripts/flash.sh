#!/usr/bin/env bash
set -euo pipefail
if [[ "${1:-}" == --help || "${1:-}" == -h ]]; then
  echo "Usage: lp-flash PORT [BAUD] (default baud: 921600)"
  echo "Builds as needed and flashes separate segments, preserving NVS/BLE bonds only on an unchanged layout."
  exit 0
fi
if (( $# < 1 || $# > 2 )); then
  echo "Usage: lp-flash PORT [BAUD]" >&2
  exit 2
fi
port="$1"
baud="${2:-921600}"
if [[ ! "$baud" =~ ^[1-9][0-9]*$ ]]; then
  echo "BAUD must be a positive integer." >&2
  exit 2
fi
cd "$(dirname "${BASH_SOURCE[0]}")/.."
source scripts/board.sh
if [[ "$variant" == production || "$variant" == open-ota || "$variant" == lab ]]; then
  echo "Sign the application offline before installation. Direct flashing of signing inputs is disabled." >&2
  exit 2
fi
# No erase-flash and no merged image: leave the NVS partition untouched.
# Explicit target selection supports flashing directly from a fresh checkout.
exec idf.py "${idf_args[@]}" -p "$port" -b "$baud" flash
