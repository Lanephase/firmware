# Hannover offline regression

The offline fixture replays a synthetic 900-second Hannover timeline. It checks
simulated movement, intersections, phase transitions and incident lifecycles.
This is separate from the signed Lab receiver profile. The fixture produces
local counters and performs no radio I/O.

The timeline is an input, `timeline.inc`: 900 C initializers of `snapshot_t`
from [loop.c](offline/loop.c), one per second. The client project exports it
from the same simulation its clients show (see [lanephase.cc](https://lanephase.cc)).
With the file in `$out`, from the firmware directory:

```bash
cc -std=c11 -Wall -Wextra -Werror -I"$out" lab/offline/loop.c -o "$out/replay"
"$out/replay"
```

The host test runs 100 cycles. With pycrate installed, the optional
`python3 lab/offline/schema_check.py "$out/timeline.inc"` checks ASN.1
round trips in memory. The standalone development target uses
`LP_OFFLINE_TIMELINE` pointing to the directory with `timeline.inc` and reports
progress over USB. No generated dataset is distributed in receiver packages.

Route geometry © OpenStreetMap contributors, ODbL.
https://www.openstreetmap.org/copyright
