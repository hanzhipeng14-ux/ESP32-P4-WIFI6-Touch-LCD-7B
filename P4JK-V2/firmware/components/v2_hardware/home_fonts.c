// Raster subsets for the fixed desktop. Dimensions and offsets in pixels.
#include "lvgl.h"
#ifdef P4_SIM
extern uint8_t sim_pixels[30607];
#define pixels sim_pixels
#else
extern const uint8_t pixels[] asm("_binary_faces_a4_start");
#endif
static const lv_font_fmt_txt_glyph_dsc_t small_data[] = {
    {0},
    {0,64,4,0,0,0}, // U+0020
    {0,192,12,11,0,0}, // U+0025
    {66,96,6,5,0,0}, // U+002D
    {81,48,3,2,0,0}, // U+002E
    {84,128,8,11,0,0}, // U+0030
    {128,128,8,11,0,0}, // U+0031
    {172,128,8,11,0,0}, // U+0032
    {216,128,8,11,0,0}, // U+0033
    {260,128,8,11,0,0}, // U+0034
    {304,128,8,11,0,0}, // U+0035
    {348,128,8,11,0,0}, // U+0036
    {392,128,8,11,0,0}, // U+0037
    {436,128,8,11,0,0}, // U+0038
    {480,128,8,11,0,0}, // U+0039
    {524,48,3,8,0,0}, // U+003A
    {536,144,9,11,0,0}, // U+0043
    {586,176,11,11,0,0}, // U+0048
    {647,128,8,11,0,0}, // U+0050
    {691,160,10,11,0,0}, // U+0055
    {746,112,7,8,0,0}, // U+007A
};
static const uint16_t small_codes[] = {0,5,13,14,16,17,18,19,20,21,22,23,24,25,26,35,40,48,53,90};
static const lv_font_fmt_txt_cmap_t small_map[] = {{
    .range_start=32, .range_length=91, .glyph_id_start=1,
    .unicode_list=small_codes, .list_length=20, .type=LV_FONT_FMT_TXT_CMAP_SPARSE_TINY
}};
static const lv_font_fmt_txt_dsc_t small_desc = {
    .glyph_bitmap=pixels, .glyph_dsc=small_data, .cmaps=small_map, .cmap_num=1, .bpp=4
};
const lv_font_t home_small = {
    .get_glyph_dsc=lv_font_get_glyph_dsc_fmt_txt, .get_glyph_bitmap=lv_font_get_bitmap_fmt_txt,
    .line_height=21, .base_line=4, .dsc=&small_desc
};
static const lv_font_fmt_txt_glyph_dsc_t ui_data[] = {
    {0},
    {774,112,7,0,0,0}, // U+0020
    {774,208,13,17,0,0}, // U+0030
    {885,208,13,17,0,0}, // U+0031
    {996,208,13,17,0,0}, // U+0032
    {1107,208,13,17,0,0}, // U+0033
    {1218,208,13,17,0,0}, // U+0034
    {1329,208,13,17,0,0}, // U+0035
    {1440,208,13,17,0,0}, // U+0036
    {1551,208,13,17,0,0}, // U+0037
    {1662,208,13,17,0,0}, // U+0038
    {1773,208,13,17,0,0}, // U+0039
    {1884,352,22,9,0,0}, // U+4E00
    {1983,352,22,18,0,-2}, // U+4E09
    {2181,352,22,17,0,-1}, // U+4E8C
    {2368,352,22,19,0,-2}, // U+4E94
    {2577,352,22,21,0,-3}, // U+4FE1
    {2808,352,22,20,0,-3}, // U+50A8
    {3028,352,22,20,0,-2}, // U+5165
    {3248,352,22,20,0,-2}, // U+516D
    {3468,352,22,20,0,-3}, // U+540C
    {3688,352,22,20,0,-3}, // U+56DB
    {3908,352,22,20,0,-3}, // U+56DE
    {4128,352,22,21,0,-3}, // U+5907
    {4359,352,22,21,0,-3}, // U+5B58
    {4590,352,22,21,0,-3}, // U+5E74
    {4821,352,22,22,0,-3}, // U+5E94
    {5063,352,22,20,0,-3}, // U+5F00
    {5283,352,22,21,0,-3}, // U+5F85
    {5514,352,22,20,0,-2}, // U+606F
    {5734,352,22,20,0,-2}, // U+6253
    {5954,352,22,22,0,-3}, // U+63A5
    {6196,352,22,21,0,-3}, // U+63A7
    {6427,352,22,21,0,-2}, // U+65B0
    {6658,352,22,20,0,-3}, // U+65E0
    {6878,352,22,20,0,-3}, // U+65E5
    {7098,352,22,20,0,-2}, // U+65F6
    {7318,352,22,19,0,-2}, // U+661F
    {7527,352,22,21,0,-2}, // U+6682
    {7758,352,22,19,0,-2}, // U+66F4
    {7967,352,22,20,0,-3}, // U+6708
    {8187,352,22,21,0,-3}, // U+671F
    {8418,352,22,22,0,-3}, // U+672A
    {8660,352,22,22,0,-4}, // U+6821
    {8902,352,22,22,0,-3}, // U+684C
    {9144,352,22,21,0,-3}, // U+6B65
    {9375,352,22,22,0,-3}, // U+6CD5
    {9617,352,22,21,0,-3}, // U+6D4B
    {9848,352,22,19,0,-2}, // U+7406
    {10057,352,22,20,0,-3}, // U+7528
    {10277,352,22,20,0,-2}, // U+76D1
    {10497,352,22,22,0,-3}, // U+7B49
    {10739,352,22,22,0,-3}, // U+7BA1
    {10981,352,22,20,0,-2}, // U+7CFB
    {11201,352,22,20,0,-2}, // U+7EBF
    {11421,352,22,21,0,-2}, // U+7EDC
    {11652,352,22,20,0,-2}, // U+7EDF
    {11872,352,22,20,0,-3}, // U+7F51
    {12092,352,22,18,0,-1}, // U+7F6E
    {12290,352,22,20,0,-3}, // U+8BBE
    {12510,352,22,21,0,-3}, // U+8BD5
    {12741,352,22,22,0,-4}, // U+8BF7
    {12983,352,22,22,0,-4}, // U+8FD4
    {13225,352,22,21,0,-3}, // U+91CD
    {13456,352,22,21,0,-3}, // U+95F4
    {13687,352,22,20,0,-3}, // U+9762
};
static const uint16_t ui_codes[] = {0,16,17,18,19,20,21,22,23,24,25,19936,19945,20076,20084,20417,20616,20805,20813,21484,22203,22206,22759,23352,24148,24180,24288,24421,24655,25139,25477,25479,26000,26048,26053,26070,26111,26210,26324,26344,26367,26378,26625,26668,27461,27829,27947,29670,29960,30385,31529,31617,31963,32415,32444,32447,32561,32590,35742,35765,35799,36788,37293,38356,38722};
static const lv_font_fmt_txt_cmap_t ui_map[] = {{
    .range_start=32, .range_length=38723, .glyph_id_start=1,
    .unicode_list=ui_codes, .list_length=65, .type=LV_FONT_FMT_TXT_CMAP_SPARSE_TINY
}};
static const lv_font_fmt_txt_dsc_t ui_desc = {
    .glyph_bitmap=pixels, .glyph_dsc=ui_data, .cmaps=ui_map, .cmap_num=1, .bpp=4
};
const lv_font_t home_ui = {
    .get_glyph_dsc=lv_font_get_glyph_dsc_fmt_txt, .get_glyph_bitmap=lv_font_get_bitmap_fmt_txt,
    .line_height=30, .base_line=6, .dsc=&ui_desc
};
static const lv_font_fmt_txt_glyph_dsc_t clock_data[] = {
    {0},
    {13907,672,35,23,3,0}, // U+002D
    {14310,672,40,53,1,-1}, // U+0030
    {15370,672,24,51,9,0}, // U+0031
    {15982,672,37,52,2,0}, // U+0032
    {16944,672,38,53,2,-1}, // U+0033
    {17951,672,41,51,0,0}, // U+0034
    {18997,672,39,52,1,-1}, // U+0035
    {20011,672,37,52,2,-1}, // U+0036
    {20973,672,36,51,3,0}, // U+0037
    {21891,672,41,53,0,-1}, // U+0038
    {22978,672,37,52,2,0}, // U+0039
    {23940,320,16,37,2,0}, // U+003A
};
static const uint16_t clock_codes[] = {0,3,4,5,6,7,8,9,10,11,12,13};
static const lv_font_fmt_txt_cmap_t clock_map[] = {{
    .range_start=45, .range_length=14, .glyph_id_start=1,
    .unicode_list=clock_codes, .list_length=12, .type=LV_FONT_FMT_TXT_CMAP_SPARSE_TINY
}};
static const lv_font_fmt_txt_dsc_t clock_desc = {
    .glyph_bitmap=pixels, .glyph_dsc=clock_data, .cmaps=clock_map, .cmap_num=1, .bpp=4
};
const lv_font_t home_clock = {
    .get_glyph_dsc=lv_font_get_glyph_dsc_fmt_txt, .get_glyph_bitmap=lv_font_get_bitmap_fmt_txt,
    .line_height=73, .base_line=15, .dsc=&clock_desc
};
static const lv_font_fmt_txt_glyph_dsc_t date_data[] = {
    {0},
    {24236,128,8,0,0,0}, // U+0020
    {24236,256,16,20,0,0}, // U+0030
    {24396,256,16,20,0,0}, // U+0031
    {24556,256,16,20,0,0}, // U+0032
    {24716,256,16,20,0,0}, // U+0033
    {24876,256,16,20,0,0}, // U+0034
    {25036,256,16,20,0,0}, // U+0035
    {25196,256,16,20,0,0}, // U+0036
    {25356,256,16,20,0,0}, // U+0037
    {25516,256,16,20,0,0}, // U+0038
    {25676,256,16,20,0,0}, // U+0039
    {25836,416,26,11,0,0}, // U+4E00
    {25979,416,26,23,0,-3}, // U+4E09
    {26278,416,26,21,0,-2}, // U+4E8C
    {26551,416,26,25,0,-4}, // U+4E94
    {26876,416,26,27,0,-5}, // U+516D
    {27227,416,26,26,0,-5}, // U+540C
    {27565,416,26,25,0,-4}, // U+56DB
    {27890,416,26,25,0,-4}, // U+65E5
    {28215,416,26,27,0,-5}, // U+65F6
    {28566,416,26,24,0,-3}, // U+661F
    {28878,416,26,26,0,-5}, // U+6708
    {29216,416,26,27,0,-5}, // U+671F
    {29567,416,26,26,0,-4}, // U+672A
    {29905,416,26,27,0,-5}, // U+6B65
    {30256,416,26,27,0,-5}, // U+95F4
};
static const uint16_t date_codes[] = {0,16,17,18,19,20,21,22,23,24,25,19936,19945,20076,20084,20813,21484,22203,26053,26070,26111,26344,26367,26378,27461,38356};
static const lv_font_fmt_txt_cmap_t date_map[] = {{
    .range_start=32, .range_length=38357, .glyph_id_start=1,
    .unicode_list=date_codes, .list_length=26, .type=LV_FONT_FMT_TXT_CMAP_SPARSE_TINY
}};
static const lv_font_fmt_txt_dsc_t date_desc = {
    .glyph_bitmap=pixels, .glyph_dsc=date_data, .cmaps=date_map, .cmap_num=1, .bpp=4
};
const lv_font_t home_date = {
    .get_glyph_dsc=lv_font_get_glyph_dsc_fmt_txt, .get_glyph_bitmap=lv_font_get_bitmap_fmt_txt,
    .line_height=35, .base_line=7, .dsc=&date_desc
};
