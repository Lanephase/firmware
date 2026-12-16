#!/usr/bin/env bash
set -euo pipefail
app="${1:?absolute Lanephase App directory}"
out="${2:?absolute output directory}"
mkdir -p "$out"
sed '/^extension TrafficPacket {/,$d' "$app/Traffic/IntersectionData.swift" > "$out/IntersectionData.swift"
swiftc -O "$app/Models/DemoCapture.swift" "$app/Models/HannoverSimulation.swift" \
    "$out/IntersectionData.swift" "$(dirname "$0")/main.swift" -o "$out/check"
"$out/check" "$app/Resources/HannoverDemo.json" "$out/timeline.inc"
