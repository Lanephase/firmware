/*******************************************************************************
 * Size: 12 px
 * Bpp: 4
 * Opts: --font Montserrat-Medium.ttf --symbols ÄÖÜäöüß· --bpp 4 --size 12 --format lvgl --no-compress --no-prefilter -o lp_12.c
 ******************************************************************************/

#ifdef LV_LVGL_H_INCLUDE_SIMPLE
#include "lvgl.h"
#else
#include "lvgl.h"
#endif

#ifndef LP_12
#define LP_12 1
#endif

#if LP_12

/*-----------------
 *    BITMAPS
 *----------------*/

/*Store the image of the glyphs*/
static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {
    /* U+00B7 "·" */
    0xa, 0x21, 0xe3,

    /* U+00C4 "Ä" */
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x3, 0xc0,
    0xe0, 0x0, 0x0, 0x0, 0x20, 0x20, 0x0, 0x0,
    0x0, 0x6f, 0x30, 0x0, 0x0, 0x0, 0xdd, 0x90,
    0x0, 0x0, 0x4, 0xe3, 0xf1, 0x0, 0x0, 0xb,
    0x80, 0xc7, 0x0, 0x0, 0x1f, 0x20, 0x6e, 0x0,
    0x0, 0x8c, 0x0, 0x1f, 0x50, 0x0, 0xef, 0xee,
    0xef, 0xb0, 0x6, 0xe2, 0x11, 0x14, 0xf2, 0xc,
    0x70, 0x0, 0x0, 0xb9,

    /* U+00D6 "Ö" */
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x9, 0x65,
    0xa0, 0x0, 0x0, 0x1, 0x0, 0x10, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x3b, 0xef, 0xb4,
    0x0, 0x5, 0xf9, 0x33, 0x8f, 0x60, 0xe, 0x60,
    0x0, 0x5, 0xf1, 0x4e, 0x0, 0x0, 0x0, 0xd5,
    0x6c, 0x0, 0x0, 0x0, 0xb7, 0x4e, 0x0, 0x0,
    0x0, 0xd5, 0xe, 0x60, 0x0, 0x5, 0xf1, 0x5,
    0xf9, 0x33, 0x8f, 0x60, 0x0, 0x3b, 0xef, 0xb4,
    0x0,

    /* U+00DC "Ü" */
    0x0, 0x0, 0x0, 0x0, 0x0, 0xd2, 0xa5, 0x0,
    0x0, 0x20, 0x10, 0x0, 0x0, 0x0, 0x0, 0x0,
    0xd6, 0x0, 0x0, 0xe4, 0xd6, 0x0, 0x0, 0xe4,
    0xd6, 0x0, 0x0, 0xe4, 0xd6, 0x0, 0x0, 0xe4,
    0xd6, 0x0, 0x0, 0xe4, 0xc7, 0x0, 0x0, 0xf3,
    0x9a, 0x0, 0x2, 0xf1, 0x2f, 0x83, 0x5d, 0xa0,
    0x4, 0xcf, 0xe8, 0x0,

    /* U+00DF "ß" */
    0x8, 0xef, 0xa1, 0x7, 0xd3, 0x2b, 0xa0, 0xc5,
    0x0, 0x4d, 0xe, 0x40, 0xa, 0x80, 0xe4, 0x2f,
    0xf4, 0xe, 0x40, 0x26, 0xf2, 0xe4, 0x0, 0xa,
    0x8e, 0x40, 0x0, 0xa8, 0xe4, 0x22, 0x5f, 0x3e,
    0x48, 0xfe, 0x60,

    /* U+00E4 "ä" */
    0x2, 0xc0, 0xd1, 0x0, 0x3, 0x3, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x8d, 0xfc, 0x30, 0xa, 0x42,
    0x9d, 0x0, 0x0, 0x1, 0xf1, 0x8, 0xde, 0xef,
    0x24, 0xe1, 0x0, 0xf2, 0x4e, 0x0, 0x7f, 0x20,
    0x9e, 0xd8, 0xf2,

    /* U+00F6 "ö" */
    0x0, 0xc2, 0x86, 0x0, 0x0, 0x30, 0x21, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x2, 0xbf, 0xe8, 0x0,
    0xe, 0xa2, 0x3e, 0x80, 0x5d, 0x0, 0x4, 0xf0,
    0x7b, 0x0, 0x1, 0xf1, 0x5d, 0x0, 0x4, 0xf0,
    0xd, 0xa2, 0x3e, 0x80, 0x2, 0xbf, 0xe8, 0x0,

    /* U+00FC "ü" */
    0x8, 0x65, 0x90, 0x0, 0x21, 0x12, 0x0, 0x0,
    0x0, 0x0, 0xf, 0x30, 0x2, 0xf0, 0xf3, 0x0,
    0x2f, 0xf, 0x30, 0x2, 0xf0, 0xf3, 0x0, 0x2f,
    0xe, 0x40, 0x4, 0xf0, 0xab, 0x22, 0xcf, 0x1,
    0xbf, 0xe6, 0xf0
};


/*---------------------
 *  GLYPH DESCRIPTION
 *--------------------*/

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {
    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,
    {.bitmap_index = 0, .adv_w = 51, .box_w = 3, .box_h = 2, .ofs_x = 0, .ofs_y = 3},
    {.bitmap_index = 3, .adv_w = 141, .box_w = 10, .box_h = 12, .ofs_x = -1, .ofs_y = 0},
    {.bitmap_index = 63, .adv_w = 161, .box_w = 10, .box_h = 13, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 128, .adv_w = 152, .box_w = 8, .box_h = 13, .ofs_x = 1, .ofs_y = 0},
    {.bitmap_index = 180, .adv_w = 130, .box_w = 7, .box_h = 10, .ofs_x = 1, .ofs_y = 0},
    {.bitmap_index = 215, .adv_w = 115, .box_w = 7, .box_h = 10, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 250, .adv_w = 122, .box_w = 8, .box_h = 10, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 290, .adv_w = 130, .box_w = 7, .box_h = 10, .ofs_x = 1, .ofs_y = 0}
};

/*---------------------
 *  CHARACTER MAPPING
 *--------------------*/

static const uint16_t unicode_list_0[] = {
    0x0, 0xd, 0x1f, 0x25, 0x28, 0x2d, 0x3f, 0x45
};

/*Collect the unicode lists and glyph_id offsets*/
static const lv_font_fmt_txt_cmap_t cmaps[] =
{
    {
        .range_start = 183, .range_length = 70, .glyph_id_start = 1,
        .unicode_list = unicode_list_0, .glyph_id_ofs_list = NULL, .list_length = 8, .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY
    }
};

/*-----------------
 *    KERNING
 *----------------*/


/*Map glyph_ids to kern left classes*/
static const uint8_t kern_left_class_mapping[] =
{
    0, 1, 2, 3, 4, 5, 6, 5,
    7
};

/*Map glyph_ids to kern right classes*/
static const uint8_t kern_right_class_mapping[] =
{
    0, 1, 2, 3, 4, 0, 5, 6,
    3
};

/*Kern values between classes*/
static const int8_t kern_class_values[] =
{
    1, 0, 0, 0, 0, 0, -3, 2,
    -2, -3, 0, -1, 1, -2, 0, 0,
    0, 0, 0, -3, 0, 0, 0, 0,
    2, -2, 0, -4, -1, 0, 0, 0,
    0, 0, 0, 1, 0, 0, 0, -2,
    0, 0
};


/*Collect the kern class' data in one place*/
static const lv_font_fmt_txt_kern_classes_t kern_classes =
{
    .class_pair_values   = kern_class_values,
    .left_class_mapping  = kern_left_class_mapping,
    .right_class_mapping = kern_right_class_mapping,
    .left_class_cnt      = 7,
    .right_class_cnt     = 6,
};

/*--------------------
 *  ALL CUSTOM DATA
 *--------------------*/

#if LVGL_VERSION_MAJOR == 8
/*Store all the custom data of the font*/
static  lv_font_fmt_txt_glyph_cache_t cache;
#endif

#if LVGL_VERSION_MAJOR >= 8
static const lv_font_fmt_txt_dsc_t font_dsc = {
#else
static lv_font_fmt_txt_dsc_t font_dsc = {
#endif
    .glyph_bitmap = glyph_bitmap,
    .glyph_dsc = glyph_dsc,
    .cmaps = cmaps,
    .kern_dsc = &kern_classes,
    .kern_scale = 16,
    .cmap_num = 1,
    .bpp = 4,
    .kern_classes = 1,
    .bitmap_format = 0,
#if LVGL_VERSION_MAJOR == 8
    .cache = &cache
#endif
};



/*-----------------
 *  PUBLIC FONT
 *----------------*/

/*Initialize a public general font descriptor*/
#if LVGL_VERSION_MAJOR >= 8
const lv_font_t lp_12 = {
#else
lv_font_t lp_12 = {
#endif
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,    /*Function pointer to get glyph's data*/
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,    /*Function pointer to get glyph's bitmap*/
    .line_height = 13,          /*The maximum line height required by the font*/
    .base_line = 0,             /*Baseline measured from the bottom of the line*/
#if !(LVGL_VERSION_MAJOR == 6 && LVGL_VERSION_MINOR == 0)
    .subpx = LV_FONT_SUBPX_NONE,
#endif
#if LV_VERSION_CHECK(7, 4, 0) || LVGL_VERSION_MAJOR >= 8
    .underline_position = -1,
    .underline_thickness = 1,
#endif
    .dsc = &font_dsc,          /*The custom font data. Will be accessed by `get_glyph_bitmap/dsc` */
#if LV_VERSION_CHECK(8, 2, 0) || LVGL_VERSION_MAJOR >= 9
    .fallback = NULL,
#endif
    .user_data = NULL,
};



#endif /*#if LP_12*/
