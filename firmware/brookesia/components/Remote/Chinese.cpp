#include "lvgl.h"
#include "esp_partition.h"
#include <algorithm>
#include <cstring>

namespace {
constexpr uint32_t count = 30699;
constexpr size_t bytes = 8 + count * (4 + 242);
const uint32_t *codes;
const uint8_t *pixels;
esp_partition_mmap_handle_t mapping;
lv_font_t cn;

bool describe(const lv_font_t *, lv_font_glyph_dsc_t *d, uint32_t cp, uint32_t) {
    if (cp < 256 || !codes) return false;
    auto it = std::lower_bound(codes, codes + count, cp);
    if (it == codes + count || *it != cp) return false;
    d->gid.index = it - codes;
    d->box_w = d->box_h = d->adv_w = 22;
    d->ofs_x = 0;
    d->ofs_y = -3;
    d->stride = 0;
    d->format = LV_FONT_GLYPH_FORMAT_A4;
    d->is_placeholder = 0;
    return true;
}

const void *bitmap(lv_font_glyph_dsc_t *d, lv_draw_buf_t *buf) {
    if (!pixels || d->gid.index >= count) return nullptr;
    auto src = pixels + d->gid.index * 242;
    if (d->req_raw_bitmap) return src;
    if (!buf || !buf->data || buf->header.stride < 22) return nullptr;
    for (int y=0; y<22; ++y) {
        auto dst = buf->data + y * buf->header.stride;
        for (int x=0; x<22; x+=2) {
            auto v = *src++;
            dst[x] = (v >> 4) * 17;
            dst[x+1] = (v & 15) * 17;
        }
    }
    return buf;
}

bool init_font() {
    auto part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "cnfont");
    const void *base = nullptr;
    if (!part || part->size < bytes ||
        esp_partition_mmap(part,0,bytes,ESP_PARTITION_MMAP_DATA,&base,&mapping) != ESP_OK) return false;
    auto hdr = static_cast<const uint32_t *>(base);
    if (memcmp(base,"CN22",4) || hdr[1]!=count) {
        esp_partition_munmap(mapping);
        return false;
    }
    codes = hdr + 2;
    pixels = reinterpret_cast<const uint8_t *>(codes + count);
    cn.get_glyph_dsc = describe;
    cn.get_glyph_bitmap = bitmap;
    cn.line_height = 26;
    cn.base_line = 5;
    return true;
}
}

extern "C" const lv_font_t *p4_font() {
    static lv_font_t ui = lv_font_montserrat_20;
    static const bool ok = init_font();
    if (ok) ui.fallback = &cn;
    return &ui;
}

extern "C" const char *p4_title(const char *name) {
    if (!name) return "";
    static const struct {const char *id, *text;} names[] = {
        {"Remote","远程控制"},{"Settings","设置"},{"DrawPanel","画板"},
        {"SquareLine","界面演示"},{"Calculator","计算器"},{"SpecAnalyzer","频谱分析"},
        {"MusicPlayer","音乐播放"},{"VideoPlayer","视频播放"},{"Camera","相机"},
        {"Xiaozhi","小智"},{"WLAN","无线网络"},{"CAN","CAN 总线"},{"RS485","RS485"}
    };
    for (auto &n:names) if (!strcmp(name,n.id)) return n.text;
    return name;
}
