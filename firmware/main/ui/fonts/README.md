# Display glyphs

These fallback glyphs extend LVGL 9.4.0's built-in Montserrat Medium faces.
Use the same font under `scripts/built_in_font` in LVGL, with the enclosed
SIL Open Font License. Generate each size from that directory using
lv_font_conv 1.5.3, retaining only the missing glyphs.

```sh
for size in 12 14 16 20 24; do
  lv_font_conv --font Montserrat-Medium.ttf --symbols 'ÄÖÜäöüß·' \
    --bpp 4 --size "$size" --format lvgl --no-compress --no-prefilter \
    -o "lp_$size.c"
done
```

Include `lvgl.h` from the component include path. The larger sizes are used
for numbers and the wordmark only.
