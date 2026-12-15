# Display glyphs

Use LVGL 9.4.0 sources and put `lv_font_conv` 1.5.3 on PATH.
From the firmware directory run `python3 scripts/ui_fonts.py /path/to/lvgl`
after adding characters. Commit the regenerated `lp_*.c` files. The script
uses Montserrat Medium under the enclosed SIL Open Font License and retains
only non-ASCII characters used by the catalogs. Larger sizes are reserved for
numbers and the wordmark. Check new scripts for shaping and font support.

`advances.json` contains pixel advances for ASCII U+0020 through U+007E in
LVGL 9.4.0 Montserrat sizes 12, 14, 16, 20 and 24. When updating LVGL, extract
the first 95 `adv_w` values after the reserved glyph of each built-in font
and round each with `(adv_w + 8) >> 4`. The validator reads the other widths
directly from the fallback fonts. It does not simulate pair kerning.
