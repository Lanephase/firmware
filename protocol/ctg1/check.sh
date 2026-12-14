#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
python3 generate.py --check
work=$(mktemp -d)
trap 'rm -f "$work/rust" "$work/swift"; rmdir "$work"' EXIT
rustc --edition 2021 -D warnings check.rs -o "$work/rust"
"$work/rust"
swiftc -swift-version 6 -warnings-as-errors CTG1.swift Capabilities.swift Check.swift -o "$work/swift"
"$work/swift"
