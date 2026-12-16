#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
app="${1:?pass the Lanephase App directory}"
out="${2:?pass a fresh output directory}"
mkdir -p "$out"
for name in lab.pub hannover.bin catalog.json; do
  [[ ! -e "$out/$name" ]] || { echo "Refusing to overwrite $out/$name" >&2; exit 1; }
done
swiftc -O "$app/Models/DemoCapture.swift" "$app/Models/HannoverSimulation.swift" main.swift -o "$out/generate"
"$out/generate" "$app/Resources/HannoverDemo.json" "$out"
