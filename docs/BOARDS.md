# Receiver boards

[`firmware/images.json`](../firmware/images.json) is the board catalog. It
defines each board's ID, flash size, release eligibility, display and
settings capabilities. Each board also has an sdkconfig fragment in
[`firmware/boards/`](../firmware/boards). This page explains the catalog
for people choosing and operating hardware. If the two disagree, the catalog
is correct.

Every layout reserves the last 128 KiB of flash for one shared NVS partition
and splits the rest after `0x20000` into two equal OTA slots.

| `LP_BOARD` | Board | Flash | Per OTA slot | Hardware differences | Status |
| --- | --- | ---: | ---: | --- | --- |
| `waveshare-c5-touch-lcd-169` | [Waveshare ESP32-C5-Touch-LCD-1.69](https://docs.waveshare.com/ESP32-C5-Touch-LCD-1.69) | 16 MiB | 8,064 KiB | 240 × 280 ST7789V2 display, CST816 touch, Lanephase UI | Reference board. Enabled for releases |
| `waveshare-c5-lcd-147` | [Waveshare ESP32-C5-LCD-1.47](https://docs.waveshare.com/ESP32-C5-LCD-1.47) | 4 MiB | 1,920 KiB | 172 × 320 ST7789 display, BOOT key, no touch, RGB status light | Tested on Lanephase hardware. Enabled for releases |
| `xiao-esp32c5` | [Seeed Studio XIAO ESP32-C5](https://www.seeedstudio.com/Seeed-Studio-XIAO-ESP32C5-p-6609.html) | 8 MiB | 3,968 KiB | Default build board | Original CITS-to-go reference board, tested upstream. Lanephase changes have not run on it |
| `waveshare-c5-zero` | [Waveshare ESP32-C5-Zero](https://www.waveshare.com/esp32-c5-zero.htm) | 4 MiB | 1,920 KiB | External IPEX antenna on GPIO26, no LED | Tested upstream ([CITS-to-go](https://codeberg.org/sascha8a/cits-to-go) #37). Lanephase changes have not run on it |
| `joyit-sbc-esp32c5` | [joy-it SBC-ESP32-C5](https://joy-it.net/en/products/SBC-ESP32-C5) | 4 MiB | 1,920 KiB | No LED (WS2812). Conservative 4 MiB limit | Untested |
| `otm-i5r-r1` | [OpenTrafficMap receiver node](https://opentrafficmap.org/) | 8 MiB | 3,968 KiB | No LED (WS2812-type chain) | Untested |
| `waveshare-c5-mini-kit` | [Waveshare ESP32-C5-MINI-KIT](https://docs.waveshare.com/ESP32-C5-MINI-KIT) | 4 MiB | 1,920 KiB | No PSRAM, no LED (WS2812B on GPIO27). External IPEX antenna on the -U variants | Untested |

Every board offers the Community, Lab and Production profiles. The 4 MiB
boards fit the Lab image with at least 10 % of an OTA slot to spare.

Connect an antenna to the Zero and to the -U variants of the MINI-KIT before
powering them. On the joy-it board use
the USB-C port labelled USB, not UART. On the OpenTrafficMap node use the
ESP32's internal USB-C port, not the CH343 serial port.

Only a board with `"releaseEnabled": true` in the catalog enters signed
releases. See the [release acceptance](FIRMWARE_RELEASE_PLAN.md#board-eligibility).
To add a board, follow [Adding a compatible board](../protocol/receiver-settings.md#adding-a-compatible-board).

## Waveshare Touch LCD 1.69

The touch receiver shows boot, enrollment, link status, C-ITS receive rate,
device information and update status. Its pairing QR code contains only the
advertised ID, for example `lanephase://pair/LP-824E`. The ID selects a
device, it does not authenticate it. LE Secure Connections then shows a
six-digit comparison value. Check all digits, including leading zeros, and
approve on both devices only when they match. A timeout, mismatch or
disconnect invalidates the prompt.

Before local enrollment the receiver asks for a language. Automatic mode
follows the connected app, a manual choice overrides it. The header menu
has four entries. Overview shows the link, receive rate and message counters.
Display and Language hold the preferences. System shows the version and board,
and can forget the pairing, restart or reset the receiver. The app's **Receiver Settings** edit the same stored record. A
changed preference is confirmed only after it is saved.

In Display, Always On disables both idle timers at the selected brightness.
Each timer can also be disabled separately. Ordinary status screens dim after
30 seconds by default. The first touch wakes the screen without activating a
control. A staged, verified update is applied with the restart button.

## Waveshare LCD 1.47

![Lanephase LCD 1.47 concept rendering](../firmware/artwork/waveshare-c5-lcd-147.png)

The [product photograph](https://www.waveshare.com/esp32-c5-lcd-1.47.htm)
served as the reference for this generated illustration. See the
[board reference](https://github.com/waveshareteam/esp32-c5-lcd-1.47/blob/main/HARDWARE_REFERENCE.md)
and [schematic](https://github.com/waveshareteam/esp32-c5-lcd-1.47/tree/main/hardware/schematics).
Never flash the 1.69 image to this board.

On a fresh receiver, release BOOT before powering on. Tap BOOT to cycle
through languages, then hold it for one second and release to save. Scan the
QR code and compare the six digits on both displays. A short press rejects the
comparison. Hold BOOT for one second and release to approve matching numbers
only. Tap to reopen an expired window. A staged update needs a one-second hold
to restart. RESET is a hardware reset and cannot navigate the UI.

| Screen | Tap BOOT | Hold BOOT for 1 s, then release |
| --- | --- | --- |
| Ready or pairing expired | Start local pairing if available | Open menu |
| Connected or waiting | Open menu | Open menu |
| Menu | Move to next item | Select device info, radio counters, brightness, language or Back |
| Device info or radio counters | Back | Back |
| Brightness or language | Preview next value | Save selection |

The menu closes after 30 seconds of inactivity. Leaving a preview without
saving restores the stored value. A comparison request or an active update
interrupts the menu. A press that began before the new screen appeared cannot
confirm it. Language and brightness are also configurable in the app. This
model has no sleep timers.

The RGB status light shows ready or waiting (blue), pairing (violet), an active
link awaiting packets (cyan), receive activity (green), firmware update progress
(amber) or an error (red). It stays dim and steady. Switch it off in the app's
Receiver Settings, or omit it from a build with
`CONFIG_LP_FEATURE_STATUS_LIGHT=n`. It uses the onboard WS2812B on GPIO8.

## Waveshare ESP32-C5-MINI-KIT

![Lanephase ESP32-C5-MINI-KIT-U rendering](../firmware/artwork/waveshare-c5-mini-kit.png)

A generated illustration of the -U variant, drawn after the
[product photograph](https://docs.waveshare.com/ESP32-C5-MINI-KIT) and the
vendor pinout. One image serves all four
variants (-KIT and -M with the module's PCB antenna, -U and -UM with an IPEX
connector for the supplied FPC antenna). See the
[board documentation](https://docs.waveshare.com/ESP32-C5-MINI-KIT) and
[schematic](https://github.com/waveshareteam/ESP32-C5-MINI-KIT/tree/main/schematic).
The module has 4 MB flash and no PSRAM, so the board uses the same
internal-heap settings as the LCD 1.47. The USB-C port is the ESP32-C5's own
USB Serial/JTAG. The RGB LED (WS2812B on GPIO27) stays off, and the CHG LED is
driven by the charger. No Lanephase build has run on this board yet.

## Headless boards

Boards without a display have no local controls. Use the app for status and
the supported system commands. Development builds open a 30-second Bluetooth
pairing window on an unowned startup and use LE Secure Connections Just Works.
Pair them in a controlled environment.

## Time and capture peripherals

All catalog boards negotiate clock and recorder service v1. The 1.69-inch
Waveshare uses a PCF85063 on the touch I²C bus at 0x51. The 1.47-inch
Waveshare shares SPI2 between the LCD and microSD with independent chip selects.
The SD bus uses GPIO 4/5/6/7 for CS/MISO/MOSI/CLK. Other boards use the
monotonic timer anchored by BLE. Storage is detected at boot. See the
[recording guide](../firmware/README.md#autonomous-capture-and-time).
