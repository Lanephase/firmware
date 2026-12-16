<p align="center">
  <a href="https://lanephase.cc"><img src="docs/media/lanephase.png" width="360" alt="Lanephase"></a>
</p>

<h1 align="center">Lanephase Firmware</h1>

<p align="center">
  A portable C-ITS receiver for ESP32-C5 boards.<br>
  Capture traffic messages and explore them over Bluetooth LE or USB.
</p>

<p align="center">
  <a href="https://github.com/Lanephase/firmware/actions/workflows/firmware.yml"><img alt="Firmware CI" src="https://github.com/Lanephase/firmware/actions/workflows/firmware.yml/badge.svg?branch=main"></a>
  <a href="LICENSE"><img alt="GPL-3.0" src="https://img.shields.io/badge/license-GPL--3.0-17433b"></a>
  <a href="firmware/Dockerfile"><img alt="ESP-IDF 6.1.1" src="https://img.shields.io/badge/ESP--IDF-6.1.1-17433b"></a>
</p>

<p align="center">
  <a href="#the-lanephase-app">App preview</a> ·
  <a href="#choose-a-board">Boards</a> ·
  <a href="#build-a-receiver">Build</a> ·
  <a href="firmware/README.md">Developer guide</a> ·
  <a href="#origins-and-license">Origins</a>
</p>

Lanephase turns an ESP32-C5 into a bridge between nearby cooperative
intelligent transport systems (C-ITS) and a phone, tablet or computer.
The receiver forwards timestamped frames. The companion app places stations
on a map and lets you inspect the messages behind them. On the Waveshare
Touch LCD, the receiver also shows pairing and connection status on its own screen.

> [!IMPORTANT]
> **Safety.** Do not rely on the displayed positions or signal phases for driving decisions. The default
> development build includes laboratory transmission support. Choose the
> receive-only profile below for capture work.

## The Lanephase app

**Coming soon to TestFlight.** [Lanephase](https://lanephase.cc) is a separate
native app for iPhone, iPad, Mac and Apple Vision Pro. Its 15-minute Hannover
simulation lets you explore moving vehicles, changing signal phases and
traffic events without connecting a receiver.

<p align="center">
  <a href="docs/media/hannover-map.png"><img src="docs/media/hannover-map.png" width="285" alt="Lanephase map of central Hannover with a simulated queue on Leibnizufer and an amber signal at Opernplatz"></a>
  &nbsp;&nbsp;
  <a href="docs/media/nearby.png"><img src="docs/media/nearby.png" width="285" alt="Lanephase Nearby view listing stations and their reported messages in the Hannover simulation"></a>
</p>

<p align="center"><em>iPhone Simulator · Synthetic data in Hannover · Map and nearby stations</em></p>

## Choose a board

The **Waveshare ESP32-C5-Touch-LCD-1.69** is the reference board for the
touch interface. Select the profile that matches the actual hardware.
Each profile reserves 128 KiB for shared NVS and provides two equal OTA slots.

| Board | Build profile | Flash | Per OTA slot |
| --- | --- | ---: | ---: |
| [Waveshare LCD 1.47](https://docs.waveshare.com/ESP32-C5-LCD-1.47) | `waveshare-c5-lcd-147` | 4 MiB | 1,920 KiB |
| Waveshare Touch LCD 1.69 | `waveshare-c5-touch-lcd-169` | 16 MiB | 8,064 KiB |
| Seeed Studio XIAO ESP32-C5 | `xiao-esp32c5` | 8 MiB | 3,968 KiB |
| OpenTrafficMap receiver node | `otm-i5r-r1` | 8 MiB | 3,968 KiB |
| Waveshare ESP32-C5-Zero | `waveshare-c5-zero` | 4 MiB | 1,920 KiB |
| joy-it SBC-ESP32-C5 | `joyit-sbc-esp32c5` | 4 MiB | 1,920 KiB |

The table shows configured capacity. The joy-it profile uses a conservative
4 MiB limit. The Zero profile selects the external antenna. Connect it before use.
See the [board notes](firmware/README.md#boards-and-variants) for hardware-specific details.

## Build a receiver

With Git and Docker installed, build the receive-only variant for the touch board.

```sh
git clone https://github.com/Lanephase/firmware.git
cd firmware/firmware
docker build -t lanephase-c5 .
docker run --rm -v "$PWD:/project" -w /project \
  -e LP_BOARD=waveshare-c5-touch-lcd-169 \
  -e LP_VARIANT=rx-only \
  lanephase-c5 ./scripts/build.sh
```

The script runs the Rust host checks and builds the application with the
pinned ESP-IDF toolchain. Find the merged image and checksum under `dist/`.
This command does not flash a device. For native builds, Nix and serial
installation, follow the [firmware guide](firmware/README.md#build).

> [!WARNING]
> **Upgrading from the old 24 KiB NVS layout?** An application-only OTA update
> cannot migrate the partition table. Read the [migration notes](firmware/README.md#storage-and-migration)
> before flashing. Repartitioning can invalidate bonds and laboratory keys.

### First connection

1. Power on a freshly provisioned development board. An unowned receiver
   opens a 30-second pairing window.
2. In Lanephase, open **Settings → Manage Receiver → Find Receiver** and
   select your board. On the touch model, follow the pairing prompt and
   enter the code shown on the display.
3. Check the link status on the receiver. The app switches from the simulation
   to live reception. The receiver remembers the paired owner across restarts.

Headless development boards use Bluetooth Just Works. Pair them in a controlled
environment. Laboratory credentials require authenticated passkey pairing.

## Inside the firmware

- **Capture and transport.** Rust and Embassy manage bounded packet buffers,
  [CTG1 framing and compatibility](protocol/ctg1/README.md) and the USB and BLE data paths. [Transport counters](docs/DEBUG_DIAGNOSTICS.md)
  help distinguish capture loss from a slow client.
- **Display and touch.** A shared UI model separates the screen state from
  the [board drivers](firmware/main/boards). The reference board uses a
  240 × 280 display.
- **Storage.** BLE bonds, owner data and the encrypted lab vault share one
  NVS partition. Lab writes check the remaining capacity before replacing a record.
- **Updates.** The [Lanephase Community profile](docs/FIRMWARE_RELEASE_PLAN.md#owner-flashable-boards)
  supports signed updates over BLE and USB after one signed USB installation.
  The [Lanephase Production profile](firmware/PRODUCTION.md) also enforces Secure Boot.
  Lanephase Lab has its own update channel on the Waveshare Touch 1.69.
  Each board and profile has one signed LPFW package. The three profiles share
  one signed release index and use [separate RSA signers](docs/FIRMWARE_RELEASE_PLAN.md#signing-identities).
  All three support rollback. Development builds cannot install OTA images. Firmware release publication is gated on
  [hardware acceptance](docs/FIRMWARE_RELEASE_PLAN.md).
- **Laboratory use.** The private certificate self-test checks key possession.
  It cannot authorize or sign public C-ITS traffic. See the [ETSI audit](firmware/ETSI-AUDIT.md)
  for open protocol, radio and trust requirements.

## Origins and license

Lanephase Firmware is a substantial evolution of
[**CITS-to-go by sascha8a**](https://codeberg.org/sascha8a/cits-to-go).
That project built on the pioneering receiver work of
[OpenTrafficMap](https://opentrafficmap.org/). We retain the upstream Git
history and acknowledge the contributors to both projects.

This fork develops the receiver independently. Lanephase adds a touch interface,
board-specific storage layouts, a receive-only build, authenticated receiver
management and a signed update workflow. The original CTG1 framing remains
the basis of the host connection.

The firmware is distributed under the [GNU General Public License v3.0](LICENSE).
The proprietary Apple app is developed separately. This repository contains
the receiver firmware, build tools, tests and documentation.

[Contributing](CONTRIBUTING.md) · [Report a security issue](SECURITY.md) ·
[Lanephase website](https://lanephase.cc)
