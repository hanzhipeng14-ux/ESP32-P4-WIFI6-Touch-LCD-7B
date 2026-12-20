#include "lvgl.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <algorithm>
#include <cstring>

namespace {
constexpr uint32_t count = 30699;
constexpr size_t bytes = 8 + count * (4 + 242);
#include "ChineseUI.inc"
constexpr size_t local_count = sizeof(ui_codes)/sizeof(ui_codes[0]);
static_assert(local_count == sizeof(ui_pixels)/sizeof(ui_pixels[0]));
const esp_partition_t *part;
const uint32_t *codes;
lv_font_t cn;

bool describe(const lv_font_t *, lv_font_glyph_dsc_t *d, uint32_t cp, uint32_t) {
    if (cp < 256) return false;
    auto local = std::lower_bound(ui_codes, ui_codes + local_count, cp);
    if (local != ui_codes + local_count && *local == cp) {
        d->gid.index = count + (local - ui_codes);
    } else {
        if (!codes) return false;
        auto it = std::lower_bound(codes, codes + count, cp);
        if (it == codes + count || *it != cp) return false;
        d->gid.index = it - codes;
    }
    d->box_w = d->box_h = d->adv_w = 22;
    d->ofs_x = 0;
    d->ofs_y = -3;
    d->stride = 0;
    d->format = LV_FONT_GLYPH_FORMAT_A8;
    d->is_placeholder = 0;
    return true;
}

const void *bitmap(lv_font_glyph_dsc_t *d, lv_draw_buf_t *buf) {
    if (!buf || !buf->data || buf->header.stride < 22) return nullptr;
    const auto id = d->gid.index;
    alignas(4) uint8_t scratch[242];
    const uint8_t *src;
    if (id >= count) {
        if (id-count >= local_count) return nullptr;
        src = ui_pixels[id-count];
    } else {
        if (!codes || esp_partition_read(part, 8 + count*4 + id*242, scratch, sizeof(scratch)) != ESP_OK)
            return nullptr;
        src = scratch;
    }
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

// The 20 MiB font partition is outside the 24-bit flash mapping window.
bool load_index() {
    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "cnfont");
    uint32_t hdr[2]{};
    if (!part || part->size < bytes ||
        esp_partition_read(part,0,hdr,sizeof(hdr)) != ESP_OK ||
        memcmp(hdr,"CN22",4) || hdr[1]!=count) return false;
    auto index = static_cast<uint32_t *>(heap_caps_malloc(count*4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!index) return false;
    if (esp_partition_read(part,8,index,count*4) != ESP_OK ||
        !std::is_sorted(index,index+count) || !std::binary_search(index,index+count,0x4e2dU)) {
        heap_caps_free(index);
        return false;
    }
    codes = index;
    return true;
}

lv_font_t init_font() {
    if (!load_index()) ESP_LOGW("cnfont","Extended font unavailable, using built-in UI glyphs");
    cn.get_glyph_dsc = describe;
    cn.get_glyph_bitmap = bitmap;
    cn.line_height = 26;
    cn.base_line = 5;
    lv_font_t ui = lv_font_montserrat_20;
    ui.fallback = &cn;
    ui.line_height = 26;
    ui.base_line = 5;
    return ui;
}
}

extern "C" const lv_font_t *p4_font() {
    static const lv_font_t ui = init_font();
    return &ui;
}

extern "C" const char *p4_title(const char *name) {
    if (!name) return "";
    static const struct {const char *id, *text;} names[] = {
        {"Cruise","巡航地图"},{"Remote","远程控制"},{"Settings","设置"},{"DrawPanel","画板"},
        {"Squareline","界面演示"},{"Calculator","计算器"},{"SpecAnalyzer","频谱分析"},
        {"MusicPlayer","音乐播放"},{"VideoPlayer","视频播放"},{"Camera","相机"},
        {"Xiaozhi","小智"},{"WLAN","无线网络"},{"CAN","CAN 总线"},{"RS485","RS485"}
    };
    for (auto &n:names) if (!strcmp(name,n.id)) return n.text;
    return name;
}
