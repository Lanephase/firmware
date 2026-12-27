# Lanephase firmware development guide

The packet pipeline, framing, parsers, buffer ownership and application
scheduling are Rust. Embassy runs five kinds of task: capture forwarding, USB
input, BLE input, statistics reporting and radio transmission. A small platform
adapter and the retained NimBLE and private-radio adapters are C. ESP-IDF still
supplies the Wi-Fi/BLE binary libraries, the USB interrupt driver, the
persistent bond store and FreeRTOS.

This is deliberately an **Embassy-on-ESP-IDF implementation**, not a claim that
Espressif's private 802.11p interface has a public Rust HAL equivalent.
Embassy's custom executor integration is described in its
[official documentation](https://docs.embassy.dev/).

| Topic | Document |
| --- | --- |
| Boards, status and operation | [docs/BOARDS.md](../docs/BOARDS.md) |
| Wire format (CTG1) and receiver profiles | [protocol/ctg1/README.md](../protocol/ctg1/README.md) |
| Receiver settings over BLE | [protocol/receiver-settings.md](../protocol/receiver-settings.md) |
| Lab transmission, DCC and lab identity | [LAB.md](LAB.md) |
| Display UI and languages | [main/ui/README.md](main/ui/README.md) |
| Factory provisioning and Secure Boot | [PRODUCTION.md](PRODUCTION.md) |
| Signing, packaging and release acceptance | [docs/FIRMWARE_RELEASE_PLAN.md](../docs/FIRMWARE_RELEASE_PLAN.md) |
| Type 6 statistics | [docs/DEBUG_DIAGNOSTICS.md](../docs/DEBUG_DIAGNOSTICS.md) |
| Workflow, CI and tests | [CONTRIBUTING.md](../CONTRIBUTING.md) |

## Terms

- **Board** (`LP_BOARD`): the hardware, defined in `images.json` and
  `boards/<id>.defaults`. The default is `xiao-esp32c5`.
- **Variant** (`LP_VARIANT`): an entry of `variants/variants.json`, usually with
  an sdkconfig fragment from `variants/`. Without a variant the build is `development`. The variants are `rx-only`,
  `open-ota`, `lab` and `production`.
- **Receiver profile**: the security profile the running image reports.
  Profile 0 is development, profile 1 is a software-verified signed OTA image
  (Community from `open-ota`, Lab from `lab`), profile 2 is Production with
  Secure Boot. See the [CTG1 contract](../protocol/ctg1/README.md).
- **Receive-only**: no TX adapter. `rx-only` is a receive-only development
  build. Community and Production images are receive-only as well.

## Build

The Dockerfile and the Nix flake pin
[ESP-IDF v6.1.1](https://github.com/espressif/esp-idf/releases/tag/v6.1.1) and
Rust 1.88.0. When upgrading ESP-IDF, verify the private HMAC adapter and build
the firmware matrix against the new release before updating the pins.

From this folder:

```sh
docker build -t lanephase-firmware .
docker run --rm -v "$PWD":/project -w /project lanephase-firmware ./scripts/build.sh
```

`scripts/build.sh` runs the host tests, formatting and lint checks, builds the
Rust RISC-V static library and the ESP-IDF application, and merges bootloader,
partition table and application into one image in `dist/`. Docker may create
build files owned by root on Linux. The signing variants (`open-ota`, `lab`,
`production`) stop after the build and leave unsigned inputs for the offline
signer.

With the **same IDF revision** installed locally:

```sh
# First activate that IDF environment using its export.sh.
rustup toolchain install 1.88.0 --profile minimal --component rustfmt,clippy
rustup target add --toolchain 1.88.0 riscv32imac-unknown-none-elf
./scripts/build.sh
```

The build script keeps an existing sdkconfig. For configuration changes use
`idf.py menuconfig` (**Lanephase Configuration**), then rerun the script.

The target is `riscv32imac-unknown-none-elf` with the C-compatible ILP32 ABI.
Rust compiles a `no_std` static library that IDF links into its normal image,
so the firmware does not depend on Rust `std` support for the ESP32-C5. Host
tests use `std`. The embedded application uses no Rust heap allocation, while
ESP-IDF and NimBLE allocate their own driver and stack memory.
`cargo build --release --features firmware --target riscv32imac-unknown-none-elf`
builds **only the Rust archive**, not a flashable image.

### Environment variables

| Variable | Default | Effect |
| --- | --- | --- |
| `LP_BOARD` | `xiao-esp32c5` | Board for building and flashing |
| `LP_VARIANT` | `development` | Variant from `variants/variants.json` |
| `LP_BUILD_DIR` | see below | Exact build directory. Use one per board and variant |
| `LP_BUILD_ROOT` | unset | Parent directory; the build uses `<root>/<board>[+variant]` (Nix sets it to `build-nix`) |
| `LP_TEST_TRACE_DIR` | unset | Lets the Lab host test write its JSON Lines trace |

Names derive from board and variant. The default board builds in `build/` and
writes `dist/lanephase-firmware.bin` with `dist/SHA256SUMS`. Every other
combination appends `-<board>` and then `+<variant>`, for example
`build-waveshare-c5-touch-lcd-169+rx-only/` and
`dist/lanephase-firmware-waveshare-c5-touch-lcd-169+rx-only.bin` with
`dist/SHA256SUMS-waveshare-c5-touch-lcd-169+rx-only`. The link map
`lanephase-firmware.map` in the build directory is the authoritative link-time
memory report.

`scripts/build_images.py --version X --out DIR` builds the catalog matrix for
releases. Its directories are named `build-release-lanephase-<board>[-<variant>]`.

## Nix (Linux)

A native flake is included for `x86_64-linux` and `aarch64-linux`. Enable Nix's
`nix-command` and `flakes` experimental features, then from `firmware/`:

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

`lp-build` runs the host checks and builds and merges the firmware. `lp-flash`
builds as needed and flashes IDF's separate segments, which keeps NVS and BLE
bonds on an unchanged layout. It does not flash the merged image. Make sure your
account can access the serial port (usually the `dialout` or `uucp` group). If
automatic reset fails, enter ROM download mode with BOOT/RESET and retry. Close
serial monitors before flashing. Do not run the commands with `sudo`.

The flake pins nixpkgs and rust-overlay to immutable commits. It verifies
Espressif's release archive, which includes the SDK submodules, and the
Espressif GCC archive by SHA-256. `flake.lock` tracks the resolved inputs. In a
Git checkout, stage new flake and `nix/` files before invoking Nix so they are
part of its source snapshot.

The first shell entry needs network access. It downloads the SDK, the compiler
and an isolated Python environment to `${XDG_CACHE_HOME:-~/.cache}/lanephase/`.
`nix/requirements.lock` pins every Python package and artifact hash. The
source-only esptool package uses the separately pinned setuptools bootstrap
with build isolation disabled. Rust crates come from `Cargo.lock`. No system
Python, Rust or Docker is needed. The flake provides a development shell and
build/flash apps, not a sandboxed `nix build` firmware derivation.
`nix build .#toolchain` builds only the patched Espressif compiler.

Nix builds in `build-nix/<board>[+variant]/` and runs host tests in
`target/nix-host/`, so Docker or local `build/` directories do not conflict.
To configure a Nix build:

```sh
nix develop
idf.py -B build-nix/xiao-esp32c5 -D IDF_TARGET=esp32c5 \
  -D "SDKCONFIG=$PWD/build-nix/xiao-esp32c5/sdkconfig" \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/xiao-esp32c5.defaults' menuconfig
lp-build
```

The scripts select the chip with `-D IDF_TARGET=esp32c5`, which creates a fresh
configuration without `set-target` and its implicit `fullclean`.

## Flash

Read the migration notes below before writing to flash. Select the same board
and variant as for the build. With a Linux USB serial device and the Docker
image from above:

```sh
docker run --rm --device /dev/ttyACM0 -v "$PWD":/project -w /project \
  -e LP_BOARD=waveshare-c5-touch-lcd-169 -e LP_VARIANT=rx-only \
  lanephase-firmware ./scripts/flash.sh /dev/ttyACM0
```

`flash.sh` refuses the signing variants. Sign those images offline and install
them as described in the [release guide](../docs/FIRMWARE_RELEASE_PLAN.md) or
the [production guide](PRODUCTION.md).

### Storage and migration

`flashMiB` in `images.json` is the only flash size setting. The build writes it,
with the matching partition table, into a generated sdkconfig fragment that
comes last. `protocol/ctg1/generate.py` generates the tables for 4, 8 or 16 MiB. The first application
starts at `0x20000`, the second halfway through flash, and both slots have the
same size. The last 128 KiB form one shared NVS partition. Factory profiles add
a separate encrypted NVS key partition.

**Migrating from the legacy 24 KiB layout requires offline reprovisioning.**
An OTA image cannot move NVS or update the table, and on 4 MiB boards the new
NVS range overlaps the old second slot. Back up recoverable settings and plan
for re-enrollment before changing layouts. Never apply the new partition table
alone to a running unit. A full reset loses bonds and private laboratory keys.
Use a fresh build directory after changing flash profiles. Once the layout is
installed, segmented application updates leave NVS in place.

The BLE owner, NimBLE bonds, system data, OTA state, display settings and the
lab vault share NVS. The encrypted lab vault is a single 309-byte blob capped at
512 bytes. Before creating or replacing it, the firmware checks `nvs_get_stats`
and budgets the full replacement plus 512 free entries (16 KiB raw). Other
writers share the remaining space, and deletion stays possible under pressure.
An NVS initialization failure keeps the flash contents and stops the application.

With empty OTA metadata the bootloader selects `ota_0`. Signed application
updates over BLE and USB need a signed profile; development builds cannot
install OTA images.

### First Bluetooth pairing

Development builds open a 30-second pairing window on an unowned startup.
Headless boards use LE Secure Connections Just Works, display boards show a
comparison value. Production builds disable the automatic window and require
explicit USB enrollment. An independent owner record controls access and is
committed before an old bond is removed.

## Boards and variants

A board build layers `sdkconfig.defaults`, `boards/<board>.defaults` and, when
set, `variants/<variant>.defaults`. Each board and variant gets its own build
directory and sdkconfig, and the catalog selects the matching partition layout.
`images.json` lists every board and the single `lanephase` firmware that runs
on them. Variants are not catalog entries. `variants/variants.json` is the only
variant table: it names each fragment, receiver profile and CMake setting, the
signing product, release image modes and the CI selection. `scripts/variants.py`
reads it for `board.sh`, `build_images.py`, the signing and release tools and
the CI matrix:

| Variant | Adds | CMake settings | Receiver profile |
| --- | --- | --- | --- |
| none | nothing | none | 0, development with TX |
| `rx-only` | `CONFIG_LP_RX_ONLY=y` | none | 0, receive-only |
| `open-ota` | signed updates, receive-only | `LP_OPEN_BOARD` | 1, Community |
| `lab` | signed updates with TX | `LP_OPEN_BOARD`, `LP_LAB_BOARD` | 1, Lab |
| `production` | Secure Boot, receive-only | `LP_PRODUCTION_BOARD` | 2, Production |

```sh
LP_BOARD=waveshare-c5-zero scripts/build.sh
LP_BOARD=waveshare-c5-zero scripts/flash.sh /dev/ttyACM0
```

To add a board, follow
[Adding a compatible board](../protocol/receiver-settings.md#adding-a-compatible-board)
and check the generated firmware and flash arguments against the board's hardware.

## Feature parity with the C firmware

| Existing feature | Rust implementation |
|---|---|
| C5 802.11p capture at 5900 MHz by default | Same PHY setup and metadata extraction in `main/radio.c` |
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

## Efficiency and overload behavior

- Packet buffers are static and bounded. Atomic leases provide exclusive access;
  queues move a lease rather than a complete frame. RX callbacks perform only
  metadata checks, one payload copy and a nonblocking enqueue.
- Each transport has its own incremental parser with in-place COBS decoding.
  There is no global parser mutex. A 1 KiB CRC lookup table replaces the original
  nibble table. Output encoding streams header, payload and CRC directly into
  COBS output without a staging buffer.
- Embassy polls only ready tasks and blocks on a counting FreeRTOS notification
  when idle. USB RX blocks on the interrupt driver. USB backpressure waits on
  notification when Rust's input pool fills.
- A dedicated radio worker contains the potentially blocking proprietary Wi-Fi
  mutex acquisition. It never blocks Embassy or the NimBLE host.
- USB and BLE output are independent, each with its own configurable slot pool.
  Both reserve two free slots for control records. BLE also keeps separate
  capture and control queues and sends control records first at record boundaries.
- USB has one writer, so record bytes never interleave. Partial writes use one
  deadline for the whole frame and insert a delimiter before the next record.
- BLE notifications are chunks of one stream. The writer fills each notification
  up to the negotiated payload size and can pack several small records into one.
  When NimBLE buffers are exhausted it waits on completion signals, checking every
  250 ms with a one-second no-progress limit. A failed partial stream is
  disconnected to resynchronize. Connection generations prevent queued output from
  reaching a later connection that reuses the handle. Each BLE record starts with a
  delimiter to recover after subscription toggles.
- Cooperative yields occur after short bursts of capture and input work rather
  than after every item. Radio TX already suspends on its completion signal.
- The activity LED starts one timer per pulse instead of restarting it for every
  accepted packet.

The application enables neither automatic light sleep nor radio power saving,
because continuous promiscuous capture needs the receiver running. Speed, power
and packet-rate improvements have not been measured on hardware.

All storage is finite. Sustained overload can drop capture frames and control
responses, including BLE writes without response. Every parsed request produces a
result or admission error, but delivery over a disconnected or saturated transport
is not guaranteed, so clients keep their own timeout policy. Debugger-visible
counters include `LP_RX_NO_BUFFER`, `LP_RX_TOO_LARGE`, `LP_BLE_INPUT_DROPS`,
`LP_OUTPUT_DROPS`, `LP_USB_OUTPUT_DROPS`, `LP_BLE_OUTPUT_DROPS` and the platform
`usb_partial_drops`. No text logs are mixed into the CTG1 byte stream. The type 6
statistics record reports rates, queues and drop counters once per second.

## Configuration and memory

`idf.py menuconfig` → **Lanephase Configuration** holds the channel, pool sizes,
packet limit, LED settings and USB write timeout. Kconfig is the source of these
defaults. CMake passes the generated sdkconfig to `build.rs`, so Rust and C
buffer bounds come from the same configuration. Standalone host tests use the
defaults. The host encoder must respect the configured packet limit.

CMake selects a 32 KiB Embassy task arena when the packet capacity exceeds
2352 bytes; a host test checks the normal task layouts. Driver buffers, task
stacks, the Bluetooth and Wi-Fi heaps and IDF static data need memory beyond the
application pools. Increase queue depths or packet sizes only after checking the
link map and the minimum runtime free heap.

## Validation

The host tests exercise the real Rust code, including independent wire-format and
CRC expectations, maximum frame sizes, every two-chunk split of a maximum TX
request, malformed input, enrollment routing and concurrent pool reuse. The
commands are in [CONTRIBUTING.md](../CONTRIBUTING.md). Physical qualification is
tracked in the [release acceptance](../docs/FIRMWARE_RELEASE_PLAN.md).
[VALIDATION.md](VALIDATION.md) and [ETSI-AUDIT.md](ETSI-AUDIT.md) are dated
records of earlier runs.

To replay captures offline in Lanephase, save one receiver's USB output, or its
concatenated BLE capture notifications, as a binary `.ctg1` file. Device
timestamps are relative.

## Autonomous capture and time

The [optional BLE service](../protocol/receiver-logger.md) works across receiver profiles.
Automatic synchronization is enabled in the app by default. Offline buffering and
persistent recording require opt-in. The logger copies accepted radio frames into
a bounded queue without waiting for storage. It writes FCS-free Radiotap PCAPNG
with channel, RSSI and drop information. The capture origin is fixed for the session.

Insert a FAT card before starting a receiver with an SD slot. The firmware never
formats it. It uses an owner-specific directory and numbered .PCG files with
PCAPNG content. OPEN.TMP is flushed every two seconds during active writes.
At restart the worker salvages complete blocks. The last unsynchronized writes
can be lost. Files rotate only when explicitly enabled. Set a limit of 1–64
files of 1–16 MiB each and an optional duration up to 24 hours. An exhausted
or removed card can stop recording. Stop before removing the card.

Without SD, one short manual recording fits the optional lp_log partition
(56 KiB or 20 KiB in Production, including a 16-byte commit header). Only
completed records survive reset. No repeated automatic flash writes are enabled.
A firmware-only OTA on a legacy partition table cannot add this partition.
Both OTA offsets and the shared NVS are unchanged. The recorder allocates up to
16 MiB at startup, bounded by the largest free PSRAM block and a reserve of
at least 1 MiB or 25% of total PSRAM, whichever is larger. Allocation retries
with smaller blocks before falling back to 8 KiB of heap. A receiver reports
the actual capacity, or zero if allocation fails.

Choose **Record to RAM** for a manual capture independent of the Bluetooth
connection. Enable **Buffer packets while disconnected** for automatic offline
capture. The latter freezes on reconnect and the app imports it automatically.
A pending RAM file blocks reuse until imported or deleted. The default ring
evicts the oldest whole packets. **Stop when RAM is full** preserves the oldest
packets instead. The duration limit also applies to RAM. Power loss or reset
clears all RAM recordings, including frozen ones.

Removing a pairing separates the new owner's archive. This is not secure
erasure. Removable media is unencrypted. Protect the card and erase it
separately before transferring the receiver.

On macOS, pair the Mac and use the receiver's native USB Serial/JTAG port
for faster retrieval. Keep Bluetooth connected to authorize each file.
No bootloader mode, reflashing or USB storage mount is required. See the
[USB read protocol](../protocol/receiver-logger.md#optional-usb-download).

## USB pairing and settings protection

[Receiver access v1](../protocol/receiver-access.md) allows a Mac to pair over USB independently
of Bluetooth. USB pairing is on by default. The optional six-digit settings
PIN is off by default. Turning off pairing also removes the registered Mac.
