# Hannover shielded lab fixture

Use only in an authorized, physically RF-isolated fixture. The software cannot
sense shielding. Stop the fixture before opening the enclosure. A signature
does not contain RF energy. No OTA, production signing or BLE setup is involved.

The simulator image is for a dedicated Waveshare ESP32-C5-Touch-LCD-1.69
development board with 16 MiB flash. It boots idle, with no display UI.
The other board runs the normal Lanephase receiver and streams USB CTG1.
Both need USB data connections to the test host. The fixture checks the
simulator acknowledgement and receiver statistics before starting.
Ctrl-C stops the run. With no valid captures for five seconds the host stops
renewing the run. The board expires a missing heartbeat after 2.5 seconds.

## Scope

Once per second the simulator submits one private experimental frame with
the complete active station snapshot. After tick 899 it repeats tick 0.
The fixture uses the existing C5 radio adapter and the normal receiver capture
path. This tests reception, framing and USB transport, not calibrated RF
performance, BLE, app map display, GeoNetworking, ETSI security or ASN.1.
Other receivers must not interpret this as a standard traffic message.

The host pins lab.pub from the trusted build directory. Never obtain that key
from an incoming frame. Each 512-byte record contains LP-TEST1, SHA-256 of
catalog.json, a big-endian uint16 tick, a count, 13 bytes per station
(index, report index, phase remaining, duration, speed in km/h or 255,
signed big-endian latitude/longitude E7), zero padding to 448 bytes and a
64-byte Ed25519 signature. A fresh build key signs only this dataset and is
never exported. This verifies dataset integrity and origin relative to the pin.
It cannot authenticate the physical sender or prevent replay. The host logs
sequence discontinuities. The receiver firmware does not promote lab data to
trusted traffic. Protect the reference files independently of the test stream.

Route geometry © OpenStreetMap contributors, ODbL.
https://www.openstreetmap.org/copyright

## Build from firmware/ on macOS

Use the repository's ESP-IDF 6.1.1 toolchain, Swift and Python with pyserial
and cryptography. Always use a new dedicated build directory.

```bash
dataset=$(mktemp -d)
bash lab/generate.sh "$HOME/Source/lanephase/App" "$dataset"
python3 lab/test_fixture.py "$dataset"
export LP_BOARD=waveshare-c5-touch-lcd-169 LP_BUILD_DIR="$dataset/build" LP_VARIANT=""
source scripts/board.sh
idf.py "${idf_args[@]}" -D "LP_HANNOVER_DATA=$dataset/hannover.bin" build
```

## Run from the prepared package

Use only the dedicated development board for the simulator image. The flash
arguments include a partition table and initial OTA selection. Never use them
on a provisioned receiver. Confirm independent physical isolation first.

```bash
shasum -a 256 -c SHA256SUMS
python3 lab/test_fixture.py .
python3 lab/fixture.py . --receiver "$RX_PORT" --simulator "$SIM_PORT" --shielded-lab --verbose
```
