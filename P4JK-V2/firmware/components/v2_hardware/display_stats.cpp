#include "v2_display_stats.hpp"
#include "esp_lcd_mipi_dsi.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "lvgl.h"
#include <atomic>

namespace {
portMUX_TYPE gate = portMUX_INITIALIZER_UNLOCKED;
uint32_t pulses;
uint32_t bar_pulses;
int64_t bar_start;
int bar_rate = -1;
std::atomic<unsigned> active{0};
static_assert(std::atomic<unsigned>::is_always_lock_free);
bool connected;
int64_t previous;
v2::DisplayStats totals{};
// Map descriptors are installed/removed under the LVGL lock. The target uses
// one synchronous SW draw unit. Never dereference a tracked source pointer.
struct Sources {
    uintptr_t first, end;
    const void *sheet,*zoom,*prior;
};
Sources sources{};
struct Frame {
    uint32_t image[unsigned(v2::MapPart::Count)],wait;
    bool nested;
    int64_t start, flush_start, wait_start;
    uint32_t flush, pixels;
};
Frame frame{};

bool IRAM_ATTR sync_event(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t *, void *)
{
    portENTER_CRITICAL_ISR(&gate);
    ++bar_pulses;
    if (active.load(std::memory_order_relaxed)) ++pulses;
    portEXIT_CRITICAL_ISR(&gate);
    return false;
}

// LVGL calls these on its own task. Count a completed render once, even when
// the adapter flushes many strips. No frame is counted for an idle refresh.
void observe(lv_event_t *e)
{
    if (!active.load(std::memory_order_relaxed)) { frame.start = 0; return; }
    const auto code = lv_event_get_code(e);
    if (code == LV_EVENT_RENDER_START) {
        frame = {};
        frame.start = esp_timer_get_time();
        return;
    }
    if (!frame.start) return;
    switch (code) {
    case LV_EVENT_FLUSH_START: {
        const auto *area = static_cast<const lv_area_t *>(lv_event_get_param(e));
        if (area) frame.pixels += lv_area_get_size(area);
        frame.flush_start = esp_timer_get_time();
        break;
    }
    case LV_EVENT_FLUSH_FINISH:
        if (frame.flush_start) frame.flush += esp_timer_get_time() - frame.flush_start;
        frame.flush_start = 0;
        break;
    case LV_EVENT_FLUSH_WAIT_START:
        frame.wait_start = esp_timer_get_time();
        break;
    case LV_EVENT_FLUSH_WAIT_FINISH:
        if (frame.wait_start) {
            auto us=uint32_t(esp_timer_get_time()-frame.wait_start);
            frame.wait+=us;
            frame.flush+=us;
        }
        frame.wait_start = 0;
        break;
    case LV_EVENT_RENDER_READY: {
        const auto duration = uint32_t(esp_timer_get_time() - frame.start);
        frame.start = 0;
        portENTER_CRITICAL(&gate);
        if (sources.first) {
            totals.map_seen=true;
            for (unsigned i=0;i<unsigned(v2::MapPart::Count);i++) totals.map_us[i]+=frame.image[i];
            totals.map_us[unsigned(v2::MapPart::Wait)]+=frame.wait;
        }
        ++totals.frames;
        totals.draw_us += duration > frame.flush ? duration - frame.flush : 0;
        totals.flush_us += frame.flush;
        totals.pixels += frame.pixels;
        if (duration > 2U * LV_DEF_REFR_PERIOD * 1000U) ++totals.slow;
        portEXIT_CRITICAL(&gate);
        break;
    }
    default: break;
    }
}
}

// Preserve the adapter's completion handlers and context. Only use a vacant
// VSYNC slot, and leave its unregister call untouched.
extern "C" esp_err_t __real_esp_lcd_dpi_panel_register_event_callbacks(
    esp_lcd_panel_handle_t, const esp_lcd_dpi_panel_event_callbacks_t *, void *);
extern "C" esp_err_t __wrap_esp_lcd_dpi_panel_register_event_callbacks(
    esp_lcd_panel_handle_t panel, const esp_lcd_dpi_panel_event_callbacks_t *cb, void *ctx)
{
    if (!cb) return __real_esp_lcd_dpi_panel_register_event_callbacks(panel, cb, ctx);
    auto copy = *cb;
    const bool attach = ctx && !copy.on_vsync && copy.on_color_trans_done;
    if (attach) copy.on_vsync = sync_event;
    auto err = __real_esp_lcd_dpi_panel_register_event_callbacks(panel, &copy, ctx);
    if (err != ESP_OK && attach)
        return __real_esp_lcd_dpi_panel_register_event_callbacks(panel, cb, ctx);
    if (err == ESP_OK) {
        portENTER_CRITICAL(&gate);
        connected = attach;
        portEXIT_CRITICAL(&gate);
    }
    return err;
}

template<class Draw>
static void measure_sw(v2::MapPart part,Draw draw)
{
    if (!sources.first || !frame.start || frame.nested || !active.load(std::memory_order_relaxed)) {
        draw();
        return;
    }
    frame.nested=true;
    const auto start=esp_timer_get_time();
    draw();
    frame.image[unsigned(part)]+=uint32_t(esp_timer_get_time()-start);
    frame.nested=false;
}

extern "C" void __real_lv_draw_sw_fill(lv_draw_task_t *, lv_draw_fill_dsc_t *, const lv_area_t *);
extern "C" void __wrap_lv_draw_sw_fill(lv_draw_task_t *t, lv_draw_fill_dsc_t *d, const lv_area_t *a)
{
    measure_sw(d->opa<LV_OPA_MAX?v2::MapPart::Alpha:v2::MapPart::Fill,[&]{ __real_lv_draw_sw_fill(t,d,a); });
}

extern "C" void __real_lv_draw_sw_label(lv_draw_task_t *, const lv_draw_label_dsc_t *, const lv_area_t *);
extern "C" void __wrap_lv_draw_sw_label(lv_draw_task_t *t, const lv_draw_label_dsc_t *d, const lv_area_t *a)
{
    measure_sw(v2::MapPart::Text,[&]{ __real_lv_draw_sw_label(t,d,a); });
}

extern "C" void __real_lv_draw_sw_layer(lv_draw_task_t *, const lv_draw_image_dsc_t *, const lv_area_t *);
extern "C" void __wrap_lv_draw_sw_layer(lv_draw_task_t *t, const lv_draw_image_dsc_t *d, const lv_area_t *a)
{
    measure_sw(v2::MapPart::Layer,[&]{ __real_lv_draw_sw_layer(t,d,a); });
}

extern "C" void __real_lv_draw_sw_border(lv_draw_task_t *, const lv_draw_border_dsc_t *, const lv_area_t *);
extern "C" void __wrap_lv_draw_sw_border(lv_draw_task_t *t, const lv_draw_border_dsc_t *d, const lv_area_t *a)
{
    measure_sw(v2::MapPart::Decor,[&]{ __real_lv_draw_sw_border(t,d,a); });
}

extern "C" void __real_lv_draw_sw_box_shadow(lv_draw_task_t *, const lv_draw_box_shadow_dsc_t *, const lv_area_t *);
extern "C" void __wrap_lv_draw_sw_box_shadow(lv_draw_task_t *t, const lv_draw_box_shadow_dsc_t *d, const lv_area_t *a)
{
    measure_sw(v2::MapPart::Decor,[&]{ __real_lv_draw_sw_box_shadow(t,d,a); });
}

extern "C" void __real_lv_draw_sw_image(lv_draw_task_t *, const lv_draw_image_dsc_t *, const lv_area_t *);
extern "C" void __wrap_lv_draw_sw_image(lv_draw_task_t *task, const lv_draw_image_dsc_t *d, const lv_area_t *area)
{
    using v2::MapPart;
    if (!sources.first || !frame.start || !active.load(std::memory_order_relaxed) || !d) {
        __real_lv_draw_sw_image(task,d,area);
        return;
    }
    const auto addr=reinterpret_cast<uintptr_t>(d->src);
    const bool tile=addr>=sources.first && addr<sources.end;
    const bool prior=d->src==sources.prior;
    const bool other=!tile && !prior && d->src!=sources.sheet && d->src!=sources.zoom;
    const bool scaled=d->scale_x!=LV_SCALE_NONE || d->scale_y!=LV_SCALE_NONE;
    const auto part=other?MapPart::OtherImage:prior?MapPart::Prior:
        d->rotation?(scaled?MapPart::Both:MapPart::Rotate):
        scaled?MapPart::Scale:tile?MapPart::Tile:MapPart::Sheet;
    measure_sw(part,[&]{ __real_lv_draw_sw_image(task,d,area); });
}

// Inclusive wall time. Touch and render can be nested in the handler.
extern "C" uint32_t __real_lv_timer_handler(void);
extern "C" uint32_t __wrap_lv_timer_handler(void)
{
    if (!active.load(std::memory_order_relaxed)) return __real_lv_timer_handler();
    const auto start = esp_timer_get_time();
    const auto delay = __real_lv_timer_handler();
    const auto elapsed = esp_timer_get_time() - start;
    portENTER_CRITICAL(&gate);
    ++totals.handlers;
    totals.handler_us += uint32_t(elapsed);
    portEXIT_CRITICAL(&gate);
    return delay;
}

namespace v2 {
void map_sources(const void *tiles,unsigned bytes,const void *sheet,const void *zoom,const void *prior)
{
    const auto first=reinterpret_cast<uintptr_t>(tiles);
    sources={first,first+bytes,sheet,zoom,prior};
}

void map_prepare_time(MapPart part,uint32_t elapsed)
{
    if (!active.load(std::memory_order_relaxed)) return;
    portENTER_CRITICAL(&gate);
    totals.map_seen=true;
    totals.map_us[unsigned(part)]+=elapsed;
    portEXIT_CRITICAL(&gate);
}

// Called by LVGL only. PC sampling resets its own window independently.
int display_hz_tenths()
{
    portENTER_CRITICAL(&gate);
    const auto now = esp_timer_get_time();
    const auto elapsed = now - bar_start;
    const bool attached = connected;
    const auto count = bar_pulses;
    if (elapsed >= 1000000) {
        bar_start = now;
        bar_pulses = 0;
    }
    portEXIT_CRITICAL(&gate);
    if (!attached) return -1;
    if (elapsed >= 1000000)
        bar_rate = int((int64_t(count)*10000000 + elapsed/2)/elapsed);
    return bar_rate;
}
bool monitoring_display() { return active.load(std::memory_order_relaxed); }

void monitor_display(bool on)
{
    active.store(0, std::memory_order_relaxed);
    (void)display_stats();
    active.store(on ? 1U : 0U, std::memory_order_relaxed);
}

void record_touch(uint32_t elapsed)
{
    portENTER_CRITICAL(&gate);
    ++totals.touches;
    totals.touch_us += elapsed;
    portEXIT_CRITICAL(&gate);
}

void observe_display(lv_display_t *display)
{
    lv_display_add_event_cb(display, observe, LV_EVENT_ALL, nullptr);
    const auto *buf = lv_display_get_buf_active(display);
    totals.bytes = lv_display_get_draw_buf_size(display);
    totals.external = buf && buf->data ? int(esp_ptr_external_ram(buf->data)) : -1;
    portENTER_CRITICAL(&gate);
    bar_start = previous = esp_timer_get_time();
    bar_rate = -1;
    bar_pulses = 0;
    pulses = 0;
    portEXIT_CRITICAL(&gate);
}

DisplayStats display_stats()
{
    portENTER_CRITICAL(&gate);
    const auto now = esp_timer_get_time();
    auto out = totals;
    out.elapsed_us = uint32_t(now - previous);
    out.syncs = connected ? int32_t(pulses) : -1;
    previous = now;
    pulses = 0;
    totals = {};
    totals.bytes = out.bytes;
    totals.external = out.external;
    portEXIT_CRITICAL(&gate);
    return out;
}
}
