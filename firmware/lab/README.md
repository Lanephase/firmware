# Hannover offline regression

The offline fixture consumes the same synthetic 900-second timeline as the
Apple app. It checks simulated movement, intersections, phase transitions
and incident lifecycles. This is separate from the signed Lab receiver profile.
The fixture produces local counters and performs no radio I/O.

From the firmware directory on macOS, with Swift and a C compiler installed:

```bash
out=$(mktemp -d)
bash lab/offline/generate.sh "$HOME/Source/lanephase/App" "$out"
cc -std=c11 -Wall -Wextra -Werror -I"$out" lab/offline/loop.c -o "$out/replay"
"$out/replay"
```

The host test runs 100 cycles. With pycrate installed, the optional
`python3 lab/offline/schema_check.py "$out/timeline.inc"` checks ASN.1
round trips in memory. The standalone development target uses
`LP_OFFLINE_TIMELINE` pointing to the generated directory and reports
progress over USB. No generated dataset is distributed in receiver packages.

Route geometry © OpenStreetMap contributors, ODbL.
https://www.openstreetmap.org/copyright
