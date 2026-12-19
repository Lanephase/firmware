# Lanephase firmware development guide

The packet pipeline, framing, parsers, buffer ownership and application scheduling
are Rust. Embassy runs five kinds of task: capture forwarding, USB input, BLE
input, statistics reporting and radio transmission. A small platform adapter and the retained NimBLE
and private-radio adapters are C. ESP-IDF still supplies the Wi-Fi/BLE binary
libraries, USB interrupt driver, persistent bond store and FreeRTOS.

This is deliberately an **Embassy-on-ESP-IDF implementation**, not a claim that
Espressif's private 802.11p interface has a public Rust HAL equivalent. It also
preserves the existing NVS-backed BLE owner-enrollment behavior. Embassy's custom
executor integration is described in its [official documentation](https://docs.embassy.dev/).

## Build

The Dockerfile and Nix flake pin [ESP-IDF v6.1.1](https://github.com/espressif/esp-idf/releases/tag/v6.1.1).
When upgrading ESP-IDF, verify the private HMAC adapter and build the firmware
matrix against the new release before updating the pins.

From this folder:

```sh
docker build -t lanephase-rust .
docker run --rm -v "$PWD":/project -w /project lanephase-rust ./scripts/build.sh
```

This runs host tests, formatting and lint checks, builds the Rust RISC-V static
library and the ESP-IDF application, and merges bootloader, partition table and
application into `dist/lanephase-firmware.bin`. Checksums are in
`dist/SHA256SUMS`. Docker may create build files owned by root on Linux.

With the **same IDF revision** installed locally:

```sh
# First activate that IDF environment using its export.sh.
rustup toolchain install 1.88.0 --profile minimal --component rustfmt,clippy
rustup target add --toolchain 1.88.0 riscv32imac-unknown-none-elf
./scripts/build.sh
```

The build script preserves an existing sdkconfig. For configuration changes use
`idf.py menuconfig`, followed by the script or `idf.py build`.

The target is `riscv32imac-unknown-none-elf`, with the C-compatible ILP32 ABI.
Rust compiles a `no_std` static library, which IDF links into its normal image.
This avoids depending on Rust `std` support for the ESP32-C5 target. Host tests
use `std`; the embedded application does not use Rust heap allocation. ESP-IDF
and NimBLE still allocate their own driver/stack memory during initialization
and radio operation.

`cargo build --release --features firmware --target riscv32imac-unknown-none-elf`
builds **only the Rust archive**, not a flashable firmware image. Use `idf.py`
or the build script for final linking. `cargo test --locked --features firmware` tests the
portable core and task storage bounds on your host. Dependencies are resolved in `Cargo.lock`.

## Nix (Linux)

A native flake is included for `x86_64-linux` and `aarch64-linux`. Enable Nix's
`nix-command` and `flakes` experimental features, then from `firmware-rs/`:

```sh
nix develop
lp-build
lp-flash /dev/ttyACM0
# Optional slower serial rate:
lp-flash /dev/ttyACM0 460800
```

Or run the same commands without staying in the development shell:

```sh
nix run .#build
nix run .#flash -- /dev/ttyACM0
```

`lp-build` runs the host checks and builds/merges the complete firmware.
`lp-flash` builds as needed and uses IDF's separate flash segments, preserving
NVS/BLE bonds on an unchanged layout. It does not flash the merged image. Select your actual serial
port and make sure your account can access it (usually the `dialout` or `uucp`
group on Linux). If automatic reset fails, enter the board's ROM download mode
using BOOT/RESET and retry. Close serial monitors before flashing.

The flake pins nixpkgs and rust-overlay to immutable commits and Rust to 1.88.0.
It verifies Espressif's v6.1.1 release archive, which includes the SDK submodules,
and the Espressif GCC archive by SHA-256. The resolved flake inputs are tracked
in `flake.lock`. In a Git
checkout, stage the new flake and `nix/` files before invoking Nix so that they
are included in its source snapshot.

First shell entry requires network access and downloads the SDK/compiler plus
an isolated Python environment under `${XDG_CACHE_HOME:-~/.cache}/lanephase/`.
Every Python package version and accepted artifact hash is in
`nix/requirements.lock`. The source-only esptool package uses the separately
pinned setuptools bootstrap, with build isolation disabled to prevent floating
build dependencies. Later entries reuse this environment; Rust crates are
resolved from `Cargo.lock` and downloaded on the first build. No system Python,
Rust installation or Docker is needed.

This flake supplies a development shell and build/flash **apps**, not a pure
`sandboxed nix build` firmware derivation: Python and Cargo downloads happen in
the development environment. `nix build .#toolchain` only builds the patched
Espressif compiler package. Do not run the commands with `sudo`.

Nix uses `build-nix/<board>/` for IDF and embedded Rust artifacts, and `target/nix-host/`
for host tests. Existing Docker/local `build/` files do not conflict, and an IDF
clean does not remove the host-test cache. Both flows share the project's
`sdkconfig` and write final images to `dist/`. Configure the Nix build with:

```sh
nix develop
idf.py -B build-nix/xiao-esp32c5 -D IDF_TARGET=esp32c5 \
  -D "SDKCONFIG=$PWD/build-nix/xiao-esp32c5/sdkconfig" \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/xiao-esp32c5.defaults' menuconfig
lp-build
```

The build and flash scripts select ESP32-C5 with `-D IDF_TARGET=esp32c5`, which
creates a fresh configuration without invoking `set-target` and its implicit
`fullclean`. An existing `build-nix/host-target/` from the earlier scripts may
stay in place; there is no need to delete `build-nix/` to recover. The Nix apps
use an explicit `path:` flake reference and select the system's development
shell, instead of passing a bare source store path to `nix develop`.

After updating the files, leave an old `nix develop` shell and enter it again to
pick up the new host-cache location, or simply run `nix run .#build` from a
regular shell. Keep your existing `flake.lock`.

For script regression checks (no hardware required):

```sh
python3 -m unittest discover -s tests -p test_build_scripts.py
```

## Flash

Read the migration notes below before writing to flash. On a blank development
board, select the same board and variant used for the build. For example, with
a Linux USB serial device and the Docker image built above:

```sh
docker run --rm --device /dev/ttyACM0 -v "$PWD":/project -w /project \
  -e LP_BOARD=waveshare-c5-touch-lcd-169 -e LP_VARIANT=rx-only \
  lanephase-rust ./scripts/flash.sh /dev/ttyACM0
```

### Storage and migration

The board profile selects a table for 4, 8 or 16 MiB. The first application
starts at `0x20000`. The second starts halfway through flash. Both slots have
the same size. The final 128 KiB form one shared NVS partition. Factory
profiles additionally provision a separate encrypted NVS key partition.

**Migrating from the legacy 24 KiB layout requires offline reprovisioning.**
An OTA image cannot move NVS or update the table. The new NVS range overlaps
the previous second slot on 4 MiB boards. Back up recoverable settings and plan
for re-enrollment before changing layouts. Never apply the new partition table
alone to a running unit. A full reset loses bonds and private laboratory keys.
Use a fresh build directory after changing flash profiles. Once the layout is
installed, segmented application updates leave NVS in place.

The BLE owner, NimBLE bonds, system data, OTA state and `lp_test` share NVS.
The encrypted lab vault is a single 309-byte blob capped at 512 bytes.
Before creating or replacing it, the firmware checks `nvs_get_stats` and
budgets the full replacement plus 512 available entries (16 KiB raw).
This admission check limits the lab writer. Other system writers share the
remaining space. Deletion remains possible under storage pressure.

With empty OTA metadata, the
bootloader selects `ota_0`. OTA transfer requires a separate update client.
Provisioned production devices support signed application updates over BLE
and USB. See the [production security and recovery guide](PRODUCTION.md) for
board selection, offline signing, and the update commands.

### First Bluetooth pairing

Development builds open a 30-second pairing window on an unowned startup.
Use these builds in a controlled environment. The headless receiver uses LE
Secure Connections Just Works. Production builds disable the automatic window
and require explicit USB enrollment.

NimBLE stores the bonds in the 128 KiB NVS partition. An independent owner
record controls access and is committed before an old bond is removed.
An NVS initialization failure preserves flash contents and stops the application.
Use the [production security and recovery guide](PRODUCTION.md) for the factory
layout and provisioning prerequisites.

## Boards and variants

`images.json` lists the boards and firmwares a release contains. A board is a
`boards/<id>.defaults` sdkconfig fragment (flash size, LED, antenna switch) on
top of `sdkconfig.defaults`. Select a board for both building and flashing with
`LP_BOARD` (default `xiao-esp32c5`). Each board and variant has a separate
build directory and sdkconfig. Use a distinct path for each profile when
overriding `LP_BUILD_DIR`. The board catalog selects the matching OTA layout.

| `LP_BOARD` | Board | Differences | Status |
|---|---|---|---|
| `xiao-esp32c5` | Seeed XIAO ESP32-C5 | none | original reference board, tested upstream; the Lanephase changes have not run on it |
| `waveshare-c5-zero` | Waveshare ESP32-C5-Zero | 4 MB flash, external antenna on GPIO26, no LED | tested by the PR #37 author |
| `waveshare-c5-lcd-147` | Waveshare ESP32-C5-LCD-1.47 | 4 MiB flash, 172 × 320 ST7789, BOOT key, no touch | development, excluded from distribution |
| `waveshare-c5-touch-lcd-169` | Waveshare ESP32-C5-Touch-LCD-1.69 | 16 MiB flash, 240 × 280 ST7789V2 display with CST816 touch and Lanephase UI | reference board for touch UI and BLE pairing |
| `joyit-sbc-esp32c5` | joy-it SBC-ESP32-C5 | 4 MB flash, no LED (WS2812) | untested |
| `otm-i5r-r1` | OpenTrafficMap receiver node | no LED (WS2812-type chain) | untested |

```sh
LP_BOARD=waveshare-c5-zero scripts/build.sh
LP_BOARD=waveshare-c5-zero scripts/flash.sh /dev/ttyACM0
```

To add a board, create its sdkconfig fragment, add the same ID to
`images.json`, and list it under the firmware variants it can run. Check the
generated firmware and flash arguments against the board's hardware. The
[Waveshare ESP32-C5-Touch-LCD-1.69 documentation](https://docs.waveshare.com/ESP32-C5-Touch-LCD-1.69)
provides the hardware specifications and pinout for the display driver.

### Waveshare LCD 1.47

![Lanephase LCD 1.47 concept rendering](artwork/waveshare-c5-lcd-147.png)

The [product photograph](https://www.waveshare.com/esp32-c5-lcd-1.47.htm) served as the reference for this generated illustration. See the [board reference](https://github.com/waveshareteam/esp32-c5-lcd-1.47/blob/main/HARDWARE_REFERENCE.md) and [schematic](https://github.com/waveshareteam/esp32-c5-lcd-1.47/tree/main/hardware/schematics). The shared ST7789 driver uses an X offset of 34 pixels and keeps microSD deselected. The 1.47 profile uses internal RAM and eight draw rows. It must not be flashed with the 1.69 image.

On a fresh Community receiver, release BOOT before powering on. Tap BOOT to cycle through languages, then hold for one second and release to save. Scan the QR code. Compare the six digits on both displays. A short press rejects the comparison. Hold BOOT for one second and release to approve only matching numbers. An expired window can be reopened with a tap. A staged update needs a one-second hold to restart. RESET is wired to hardware reset and cannot navigate the UI.

| Screen | Tap BOOT | Hold BOOT for 1 s, then release |
| --- | --- | --- |
| Ready or pairing expired | Start local pairing if available | Open menu |
| Connected or waiting | Open menu | Open menu |
| Menu | Move to next item | Select device info, radio counters, brightness, language or Back |
| Device info or radio counters | Back | Back |
| Brightness or language | Preview next value | Save selection |

The menu closes after 30 seconds of inactivity. Leaving a preview without saving restores the stored value. A comparison request or active update interrupts the menu. A press that began before the new screen appeared cannot confirm it. Language and brightness are also configurable from the app. Sleep timers are unavailable on this model.

The onboard RGB status light shows ready or waiting (blue), pairing (violet),
an active link awaiting packets (cyan), linked receive activity (green),
firmware update progress (amber), or an error (red). The status light stays
dim and uses steady colours. Switch it off in Lanephase Receiver Settings
when the connected receiver advertises RGB support, or omit it with
`CONFIG_LP_WAVESHARE_147_STATUS_LIGHT=n`. The indicator uses the onboard
WS2812B on GPIO8. [Waveshare board documentation](https://docs.waveshare.com/ESP32-C5-LCD-1.47)

### Receiver display and touch

The Waveshare board profile enables the Lanephase UI. It renders boot,
enrollment, link status, C-ITS receive rate, device information and update
status from firmware state. The touch receiver QR contains only the advertised
ID, for example `lanephase://pair/LP-824E`. The ID selects a device, it does
not authenticate it. LE Secure Connections generates a six-digit comparison
value during pairing. Check all digits, including leading zeros, and approve
on both devices only when they match. The touch response is scoped to the
current prompt. A timeout, mismatch or disconnect invalidates the prompt.
Display-only firmware still uses passkey entry. Never log passkey links.

#### Receiver settings

The [versioned receiver contract](../protocol/receiver-settings.md) binds the
Apple app to each board's runtime capabilities. Open the header menu on a
touch receiver or choose **Receiver Settings** in the app. Both use the same
revisioned settings record in NVS (namespace `lp-control`, key `prefs-v1`).
The device confirms a changed preference only after the record commits.

Touch receivers ask for a language before local enrollment. Automatic mode
follows the connected app. Manual selection overrides it. The menu exposes
overview, radio activity, Bluetooth, display, language, system and firmware.
On a headless board use the app for status and supported system commands.
A display or backlight failure removes the corresponding controls.

In Display, choose Always On to disable both idle timers at the selected
brightness. On the receiver the change is immediate. In the app, save the
changes to apply them. Each timer can also be disabled separately or restored
by selecting a nonzero delay. Both preferences survive a restart.

#### Add a display language

From the firmware directory, run `python3 scripts/ui_catalog.py --new it --name Italiano`
and translate the blank entries in `main/ui/locales/it.json` using `en.json` as a reference.
Use a lowercase ISO 639-1 filename and the native name. Never change or reuse
a shipped numeric ID. Resolve any ID collision before merging parallel additions.
Use explicit `\n` breaks in two-line fields. Run `python3 scripts/ui_catalog.py`
to check completeness, character coverage and estimated widths on the 240 × 280
display. For missing characters follow the [font instructions](main/ui/fonts/README.md).
Build normally. CMake generates read-only tables for the scrolling language picker and BLE
lookup. The device needs no JSON parser. Verify the rendered views before shipping.
Append the language code to the settings contract and add the matching Xcode localization and picker entry. The current layout supports
left-to-right text and available Montserrat glyphs. Regional variants share one
language code.

Development builds open an enrollment window on an unowned startup. The
Waveshare shows a QR code and requests confirmation during pairing. Touch
can open another window on an unowned unit or close an active local window.
Production retains explicit USB enrollment. Touch cannot change the owner.
A staged, verified update can be applied with **Neu starten**. Ordinary status
screens dim after 30 seconds; the first touch wakes the screen without
activating a control.

For another display board, implement the interface in
`main/ui/display.h` and select the UI in its board configuration. The state
reducer and LVGL layout do not reference the Waveshare pins or touch controller.
The present layout uses a 240 × 280 reference canvas and scales to the display
dimensions reported by the board. The status UI continues to operate if only
touch is unavailable. A failed display initialization leaves USB, BLE and
capture available. The reusable logo source and RGB565 sprite are in
`main/ui/`.


A special-feature firmware is an sdkconfig fragment in `variants/<name>.defaults`
plus a `firmwares` entry in `images.json`; build it locally with
`LP_VARIANT=<name>`. `scripts/build_images.py --version X --out DIR` builds
every image and writes `firmware-manifest.json` (used by the release script).

## Lab limits and discovery

See the [ETSI audit](ETSI-AUDIT.md) for outstanding trust and RF evidence.
See [CCA measurement](CCA.md) for the optional experimental counter probe.
The optional `LP_VARIANT=rx-only` profile omits the private C-ITS TX adapter
and rejects requests on both transports. Use an isolated build directory and
verify `CONFIG_LP_RX_ONLY=y`. The setting is independent of Secure Boot.

CTG1 v1 type 9 is a 12-byte read-only query with the request ID at offset 8.
Type 10 returns a 48-byte header with the same ID, an OTA profile byte at
offset 12, three reserved zeros and a 32-byte zero-padded ASCII descriptor
of the running image. Board-aware builds use `version@boardDigest`. Profile
0 has OTA disabled. Profile 2 requires provisioned hardware Secure Boot.
The descriptor does not attest physical board identity.

The bridge limits local TX residence to one second from the first accepted
fragment, including waits before driver handoff. Stale jobs return
`ESP_ERR_TIMEOUT`. Active or staged updates and in-flight TX requests are
mutually exclusive. Lab firmware also caps residence by the remaining
GeoNetworking lifetime and applies the separate DCC gate described below.

USB and BLE share the TX pool, the transmit task and the DCC gate. A Lab host
test drives both producers through the real input and transmit tasks on a
virtual clock. It checks that each result returns only to its producer with
the original request ID, that pool exhaustion rejects only the request that
did not fit, that DCC wait codes count down with elapsed time and that the
receiver profile is unchanged after the load. With `LP_TEST_TRACE_DIR` set,
the test writes a JSON Lines trace that depends only on the build
configuration and the virtual clock. CI runs it for the default, Lab and
receive-only builds, repeats the run, requires identical traces and keeps
them as the `firmware-host-traces` artifact.

## Feature parity

| Existing feature | Rust implementation |
|---|---|
| C5 802.11p capture at 5900 MHz by default | Same PHY setup and metadata extraction in `main/platform.c` |
| Broadcast-only filtering, optional unicast | Rust callback admission, same Kconfig switch |
| Full raw frame capture without FCS | Same C5 `dump_len` path; non-HE fallback subtracts four FCS bytes |
| RSSI, receive state/type, timestamp, sequence | Same CTG1 type 1 header and CRC-32/IEEE |
| USB Serial/JTAG stream | IDF interrupt-backed RX, dedicated bounded output worker |
| BLE UART service | Same service/RX/TX UUIDs, Lanephase advertising name with LP device ID when available |
| BLE MTU / fast interval | MTU 517, 7.5–15 ms requested interval, client controls PHY request |
| BLE owner enrollment | One-shot 30-second window on an unpaired boot or on USB request; USB types 4/5 and response unchanged |
| Persistent owner bond | NimBLE Secure Connections, encrypted RX, encrypted/bonded notifications |
| Replacement owner / stale-key recovery | Existing owner replaced after successful pairing; explicit enrollment needed |
| Raw TX over either transport | Same type 2 request, fixed pool, 12 Mbit/s / 11a / BW20 radio adapter |
| Correlated TX results and echo | Type 3 to the requester only, full echo by default |
| Configurable LED pulse | GPIO27, active low, 35 ms by default, one-shot hardware timer service |

### Synthetic Workbench streams

The Lanephase app's synthetic stream controller uses the existing CTG1 type 2
path in the Lab profile. The host supplies complete link/network/facilities
frames, including every ASN.1 field, source identity and generation timestamp.
The firmware does not reinterpret Workbench labels, sensor values or Hannover
scenario state. It accepts supported-size opaque frames regardless of their
facilities family, subject to the same queue, deadline, connection and profile
checks as other Lab submissions. No new firmware feature bit or wire revision is
needed for these host encoders.

The app generates unsigned or privately signed Lab frames with SHB, TSB, GUC,
GAC and GBC data profiles. Security envelopes and GeoNetworking headers are
constructed and validated by the app; the firmware transports their complete
bytes. Lab firmware 0.22.0 also disables the broadcast-only capture filter for
GeoUnicast test reception. A stale Lab sdkconfig retaining that filter is rejected
at configure time. Community and Production capture defaults are unchanged.
This does not add service-specific GeoNetworking routing, signing, channel occupancy measurement
or access-layer congestion control to the receiver. An accepted submission is
not evidence of over-air reception. Validate the complete host-to-radio path
with an independent receiver before relying on RF results.

### Lab DCC sample input

Lab firmware accepts an external channel-busy sample over USB when a calibrated
on-board CCA source is not selected. CTG1 type `0x40` is a 16-byte header with a
sequence number (`UInt32` at offset 8) and the busy time in microseconds
(`UInt32` at offset 12), followed by the normal CRC32, COBS encoding and zero
delimiter. Busy time covers the preceding 100 ms and must be from 0 through
100,000 microseconds. The record is ignored over BLE, on non-Lab profiles, and
when `CONFIG_LP_CCA_CALIBRATED` selects the on-board source.

The host bridge forwards one measured busy-time value per input line. It does
not estimate CBR from packet captures or create probe readings. Install
`pyserial`, then pipe the CCA probe's decimal microsecond output to the Lab USB
device:

```sh
probe-cbr --window-ms 100 | python3 scripts/dcc_sample_bridge.py /dev/cu.usbmodem1101
```

The firmware rejects malformed, out-of-order, too-fast and stale samples. Two
consecutive samples spaced 80 to 120 ms apart are needed for an adaptive update.
Missing data or a gap selects the restrictive duty fraction `δ = 0.0006`.
The DCC control value updates every 200 ms using the adaptive algorithm in
ETSI TS 102 687 V1.2.1 clause 5.4. The gate follows Annex B packet occupancy
timing and estimates airtime conservatively at 10 MHz and 6 Mbps, including
FCS, OFDM service and tail bits, symbol padding, and preamble/signalling time.

If the gate is closed, the radio worker returns the normal Type 3 result with
status `0x0DCC0000 | waitMilliseconds`, where the wait is 1 to 1,000 ms. It
does not transmit or retain the job for later. The host must treat this as an
explicit deferral. It may re-evaluate the route, remaining lifetime and live
inputs after that delay. An unknown submission outcome must never trigger
an automatic retry. This Lab path depends on
the quality and freshness of the external measurement source. It is not a
claim of calibrated CBR measurement or radio compliance.

### Read-only DCC telemetry

Lab builds advertise CTG1 feature bit 6 and accept the version 1.1 type 15
query. The correlated type 16 response contains the admitted sample state, DCC
fallback, controller duty, remaining gate delay, estimated airtime, radio queue
occupancy and since-boot counters. The request is available on USB and BLE and
does not alter the measurement or transmission state. The original type 6
statistics record remains unchanged. See the [complete wire contract](../protocol/ctg1/README.md#read-only-lab-dcc-snapshot-contract-11)
and the [synthetic CTG1 fixture](../protocol/ctg1/vectors.hex).

The DCC response distinguishes missing data from an idle zero-busy window. It
contains no device identifier. Enabling `CONFIG_LP_CCA_PROBE` also sets a flag
in the response, but probe records remain separate USB-only type `0x41`
diagnostics with their existing device-specific data. The response is assembled
from an atomic snapshot, so a client does not make the radio worker wait on the
gate mutex to read telemetry.

### TX request and reply contract (CTG1 v1, little endian)

Type 2 has a 16-byte header. The request ID (u32 at offset 8), packet length
(u16 at 12) and flags (u16 at 14) precede the packet. Bit 0 selects system
sequencing. Set bit 1 (0x0002) per request to suppress the successful echo
since firmware 0.7.0. Firmware 0.23.0 adds the negotiated bit 2 for compact
Lab [TX reports](../protocol/ctg1/README.md#lab-unicast-tx-report). Clients requesting compact results
must also accept full echoes from older receivers. The USB monitor supports
this option with `--compact`.

Type 3 retains its 20-byte header with ID (u32 at 8), status (i32 at 12),
original length (u16 at 16) and two bytes at 18–19 reserved for the optional report. Only successful
legacy results include the packet. Compact and error results occupy 24 bytes
with CRC, 26 with COBS and terminator, 27 with the BLE resync delimiter.
Subscribe before writing over BLE. Unsubscribing invalidates the session,
including incomplete input, pending replies and jobs still awaiting dispatch.
Use distinct IDs for outstanding requests. A missing reply leaves submission
unknown. Do not retry automatically, as IDs provide correlation only.

Bad CRC and size errors return the original ESP-IDF error codes. Unknown types
and malformed COBS records are ignored. Capture sequence wraps as a `u32`.
Receive timestamps retain the original Wi-Fi timestamp semantics, including the
hardware timestamp's rollover; they are not converted to Unix time.

A successful result means that the private HMAC API returned success. It is not
an over-the-air acknowledgement. The echo contains submitted bytes; hardware
sequence insertion/FCS generation can modify what goes on air. The new adapter
propagates HMAC's declared `esp_err_t` return, which the supplied C implementation
ignored. That private API and its ownership assumptions still require RF bench
validation against the pinned binary libraries.

### Lab hop receipts

Only the signed Lab board variant exposes TX reports. The radio worker observes
a bounded completion window after the private HMAC call. The callback runs in
the Wi-Fi task and copies no driver pointers. A late or unmatched callback
cannot trigger a retry. The native MAC ACK qualification bit stays clear until
the tests in [VALIDATION.md](VALIDATION.md#native-hop-observations) pass.
The firmware performs no automatic retransmission. The application can sign
a private one-hop receipt after verifying an incoming unicast and submit it
through the ordinary DCC-controlled radio path. Applications own issuer trust,
receipt deadlines, alternate routes and duplicate suppression.

## Efficiency and overload behavior

- Packet buffers are static and bounded. Atomic leases provide exclusive access;
  queues move a lease rather than a complete frame. RX callbacks perform only
  metadata checks, one payload copy and a nonblocking enqueue.
- Each transport has its own incremental parser, with in-place COBS decoding.
  There is no global parser mutex. A 1 KiB CRC lookup table replaces the original
  two-lookups-per-byte nibble table. Output encoding streams header, payload and
  CRC directly into COBS output, eliminating the decoded output staging buffer.
- Embassy polls only ready tasks and blocks on a counting FreeRTOS notification
  when idle. No application poll tick is used. USB RX blocks on the interrupt
  driver. USB backpressure waits on notification when Rust's input pool fills.
- A dedicated radio worker contains the potentially blocking proprietary Wi-Fi
  mutex acquisition. It never blocks Embassy or the NimBLE host.
- USB and BLE output are independent. USB has four static output slots. BLE
  has a separately configurable output pool (12 slots by default), so BLE burst
  capacity is no longer coupled to the Wi-Fi RX pool. Both transports reserve
  two free output slots for control; BLE also has distinct capture/control queues
  and selects control records first at record boundaries.
- USB has one writer, so record bytes never interleave. Partial writes use one
  deadline for the whole frame and insert a delimiter before the next record.
- BLE writes and notifications are chunks of the same stream. The BLE writer
  fills each ATT notification up to the negotiated payload size and can pack
  multiple small CTG1 records into one notification. Notifications wait on
  completion signals when NimBLE buffers are exhausted, checking at 250 ms
  intervals with a one-second no-progress limit. A failed partial notification
  stream is disconnected to resynchronize. Connection generations prevent
  queued output from being delivered to a later connection with a reused handle.
  Each BLE output record has a leading delimiter to recover after subscription
  toggles as well.
- Overlong input is discarded through its delimiter. BLE RX overflow rejects
  the chunk and discards through the next delimiter. Disconnect resets partial
  BLE input. A failed chunk cannot be spliced into a valid request.
- Cooperative yields occur after short bursts of capture/input work rather than
  after every item, preserving fairness without paying a wake/poll cycle per
  packet. Radio TX already suspends on its completion signal and needs no extra
  yield.
- The activity LED starts one timer per pulse instead of restarting its timer on
  every accepted packet, avoiding high-rate timer-queue churn.

The application does not enable automatic light sleep or radio power-saving:
continuous promiscuous capture needs the receiver running. Lower CPU overhead
is an architectural goal; speed, power and packet-rate improvements have not
been measured on hardware.

All storage is finite. Sustained overload can still drop capture frames and
control responses (including write-without-response BLE input). Every parsed
request produces a result or admission error, but delivery over a disconnected
or saturated transport is not guaranteed. Clients should retain its request
timeout/retry policy. Debugger-visible counters include `LP_RX_NO_BUFFER`,
`LP_RX_TOO_LARGE`, `LP_BLE_INPUT_DROPS`, `LP_OUTPUT_DROPS`,
`LP_USB_OUTPUT_DROPS`, `LP_BLE_OUTPUT_DROPS` and the platform
`usb_partial_drops`. No textual logs are mixed into the CTG1 byte stream.

## Configuration and memory

Run `idf.py menuconfig` → **Lanephase Configuration**. The original channel,
pool sizes, packet limit, LED GPIO/polarity/pulse and USB write timeout remain
available. The old USB read timeout is retained in Kconfig for compatibility but
is unused: reads now wait indefinitely for driver input.

CMake passes the generated sdkconfig to `build.rs`; Rust buffer bounds and C
bounds come from the same configuration. Standalone host tests use defaults.
The host encoder must respect the configured packet limit.

Default application buffer/task storage is now about 87 KiB: 8 capture slots,
4 TX slots, two 4-slot input pools, a 16 KiB Embassy task arena, 4 USB output
slots and 12 BLE output slots. These defaults trade roughly 9.6 KiB of additional
static BLE burst buffering for fewer short-stall drops; increase
queue depths only after checking the memory map and minimum runtime free heap.
The NimBLE MSYS-2 pool uses 24 blocks. Driver buffers, task stacks, the Bluetooth /
Wi-Fi heaps, and IDF static data need additional memory. The IDF main-task stack
is 12 KiB. CMake selects a 32 KiB task arena when packet capacity exceeds 2352
bytes; the normal task layouts are checked by a host test. Larger pool/packet
settings consume more SRAM and must be checked against the linked map and
runtime free heap.
`build/lanephase-firmware.map` is the authoritative link-time memory report.

## Validation

See `VALIDATION.md` for the checks actually run for this delivery and the
remaining hardware acceptance checks. Tests exercise the actual Rust code,
including independent wire-format/CRC expectations, maximum frame sizes,
every two-chunk split of a maximum TX request, malformed inputs, enrollment
routing and concurrent pool reuse.

## 1 Hz diagnostic statistics

Family counters also recognize the bounded inline signed-data envelope used by the app's reference MAPEM and SPATEM captures. They do not authenticate the sender or validate signatures. Detached and encrypted payloads remain unclassified. Save one receiver's USB output or concatenated BLE capture notifications as a binary `.ctg1` file for offline replay in Lanephase. Device timestamps are relative.

The firmware emits CTG1 type 6 once per second as a control/diagnostic record. It reports eligible Wi-Fi RX and accepted-capture rates, USB/BLE capture-output rates, transport byte/notification rates, queue occupancy, cumulative drop/error counters, and current BLE MTU/connection/PHY parameters. The periodic ESP timer only wakes an Embassy task; framing and transport submission remain outside the timer callback. See `../docs/DEBUG_DIAGNOSTICS.md` for the wire layout and counter interpretation.

## Developer lab identity (0.8.0)

This optional local self-test is available on developer builds, including RX-only.
Production and signed-update profiles exclude the implementation. A bonded owner
with authenticated pairing and notifications enabled is required for all
operations except status. Headless Just Works enrollment cannot provision keys.
Use only trusted development firmware and a controlled Bluetooth environment.

The receiver generates two independent P-256 keys with PSA Crypto. A single
AES-256-GCM envelope in NVS namespace `lp_test`, key `vault1`, holds the private
scalars, pinned test authority public key and test records. Each save uses a fresh
random 96-bit nonce. The owner app supplies a per-receiver wrapping key over the
encrypted BLE session for each protected operation. The signing keys have no
private export command. Software protection assumes trusted firmware and RAM.
A modified firmware could capture the wrapping key. There is no hardware
attestation, secure deletion guarantee, trusted UTC source or rollback counter.
The device does not program eFuses. OTA keys and BLE bonds are separate.

CTG1 request type 11 and reply type 12 use a 16-byte header. Bytes 8–11
hold the little-endian transaction ID. Bytes 12–15 hold the operation,
version 1, status (zero in requests) and zero. The normal CRC and COBS apply.
USB rejects these requests. A reply always has a 196-byte body. Failed
operations zero it. Success starts with bit flags for presence, authenticated
owner, Secure Boot, flash encryption and issued records (after unlock).
The remaining bytes are public output with zero padding.

| Op | Request after header | Output after flags |
| --- | --- | --- |
| 0 Status | empty | empty |
| 1 Create | wrapping key + authority public key | public keys |
| 2 Read | wrapping key | public keys |
| 3 Install | wrapping key + records + owner time | public keys |
| 4 Prove | wrapping key + owner time + 32 random bytes | two raw 64-byte signatures |
| 5 Certificates | wrapping key | records |
| 6 Remove | wrapping key | empty |
| 7 Rotate ticket | wrapping key | public keys, records invalidated |

Public keys are X9.63 uncompressed points in device, ticket, authority order.
Times are little-endian UInt64 Unix seconds. Records comprise issue time,
enrollment expiry (up to 30 days), ticket expiry (up to 24 hours) and two raw
P-256 signatures. The private Lanephase-Lab-v1 domain separates enrollment,
ticket and possession checks. Only fixed transcripts can be signed. No ETSI
certificate, traffic signing, authorization service or general signer is exposed.

After an interrupted create or rotation, reconnect and inspect the state before
issuing certificates. Never retry a mutation automatically. Remove the lab
identity with the original Apple device before changing owners. A lost wrapping
key cannot be recovered from exported JSON. Recovery then requires a controlled
physical reset of lab storage. Erasing all NVS also removes unrelated settings
and bonds. No such erase occurs automatically.

### Firmware Manager catalog

Set the boolean `releaseEnabled` on each board in `images.json`. Only explicitly enabled boards with packaged images enter the signed release index. CI can still build disabled boards. The switch takes effect in newly generated releases and does not revoke previous signatures. The catalog supplies manufacturer, product URL, chip, flash capacity, optional display specifications, settings capabilities and localized hints. The generator embeds `artwork/<id>.png` in the index and includes it in the signed package. Refresh the app's offline snapshot with `python3 scripts/release_index.py preview <path-to-app>/App/Resources/FirmwareBoards.json`. Retailer offers remain regional and are served separately.
