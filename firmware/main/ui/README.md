# Receiver UI

The UI renders firmware state; it owns no protocol or radio logic. `model.c`
reduces firmware events to a display state. The LVGL layer lays that state out
on a 240 × 280 reference canvas and scales it to the dimensions the board
reports:

- `state.c` holds the state other tasks publish (pairing, packet rate, OTA
  progress) and the board's capabilities.
- `widgets.c` has the scaled drawing primitives and the pairing QR code.
- `ui.c` draws the screens, reads touch and keys and refreshes the view.
- `menu.c` is the settings menu, as touch pages and as the key menu.
- `compact.c` lays out the narrow key-driven panels.

`ui_internal.h` is shared by these files only. None of them references board
pins or the touch controller. The
operator view of each board is in [docs/BOARDS.md](../../../docs/BOARDS.md).

A board enables the UI in its sdkconfig fragment and implements
[`display.h`](display.h), as [`boards/waveshare_st7789.c`](../boards/waveshare_st7789.c)
does for both Waveshare displays. The status UI keeps working when only touch is
unavailable. A failed display initialization leaves USB, BLE and capture
running and removes the display controls from the settings record. The logo
source and its RGB565 sprite are `lanephase_mark.svg` and `lanephase_mark.rgb565`.

Display preferences are part of the [receiver settings contract](../../../protocol/receiver-settings.md).
The board's brightness, dim and sleep options come from the catalog; CMake
generates `lp_controls.h` from them.

## Add a display language

From `firmware/`, run `python3 scripts/ui_catalog.py --new it --name Italiano`
and translate the blank entries in `main/ui/locales/it.json`, using `en.json`
as the reference. Use a lowercase ISO 639-1 file name and the native language
name. Never change or reuse a shipped numeric ID, and resolve ID collisions
before merging parallel additions. Use explicit `\n` breaks in two-line fields.

Run `python3 scripts/ui_catalog.py` to check completeness, character coverage
and estimated widths on the 240 × 280 display. For missing characters follow
the [font instructions](fonts/README.md). CMake generates read-only tables for
the language picker and the BLE lookup, so the device needs no JSON parser.
Verify the rendered views before shipping. Then append the language code to the
settings contract and add the matching app localization and picker entry.

The layout supports left-to-right text and the available Montserrat glyphs.
Regional variants share one language code.
