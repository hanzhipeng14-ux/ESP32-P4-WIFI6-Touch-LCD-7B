#include "test_app.hpp"
#ifndef P4_SIM
#include "map_app.hpp"
#endif
#include "v2_statusbar.hpp"
#include "v2_gesture.hpp"
#include "v2_trace.hpp"
#include "esp_heap_caps.h"
#include "lvgl.h"

namespace v2::taskmgr::test_app {
namespace {
constexpr size_t bytes = 64 * 1024;
constexpr const char *tags[] = {"test1","test2","test3","test4"};
constexpr const char *titles[] = {"Test 1","Test 2","Test 3","Test 4"};
static_assert(app::capacity == 4);
enum class Fault : uint8_t { Normal, Stop, View, Buffer };
constexpr const char *modes[] = {"Normal","Stop Fail","Release Fail","Partial Fail"};
constexpr const char *actions[] = {"fault_normal","fault_stop","fault_view","fault_buffer"};
static_assert(sizeof(Fault)*app::capacity <= 64);
struct Client {
    Fault fault{};
    app::Id id{};
    uint32_t parent{};
    Lease buffer{}, view{};
    lv_obj_t *counter{};
};
Client clients[app::capacity];

Client *find(app::Id id)
{
    for (auto &c : clients)
        if (id && c.id == id) return &c;
    return nullptr;
}

lv_obj_t *root(Client &c) { return static_cast<lv_obj_t *>(c.view.handle); }
uint32_t &value(Client &c) { return *static_cast<uint32_t *>(c.buffer.handle); }

bool inject(Client &c, Fault stage)
{
    if (c.fault != stage) return false;
    c.fault = Fault::Normal;
    return true;
}

void mode(lv_event_t *event)
{
    auto &c = *static_cast<Client *>(lv_event_get_user_data(event));
    trace::Scope change({tag(c.id),"ui","fault_mode"});
    if (app::foreground() != c.id) {
        change.result = ESP_ERR_INVALID_STATE;
        return;
    }
    const auto index = (unsigned(c.fault)+1)%4;
    trace::Scope selected({tag(c.id),"ui",actions[index]},change.id());
    c.fault = static_cast<Fault>(index);
    lv_label_set_text_static(lv_obj_get_child(lv_event_get_target_obj(event),0),modes[index]);
}

esp_err_t release_buffer(void *data)
{
    for (auto &c : clients)
        if (c.buffer.handle == data && inject(c,Fault::Buffer)) return ESP_FAIL;
    heap_caps_free(data);
    return ESP_OK;
}

esp_err_t release_view(void *obj)
{
    for (auto &c : clients)
        if (c.view.handle == obj && inject(c,Fault::View)) return ESP_FAIL;
    lv_obj_delete(static_cast<lv_obj_t *>(obj));
    return ESP_OK;
}

void increment(lv_event_t *event)
{
    auto &c = *static_cast<Client *>(lv_event_get_user_data(event));
    trace::Scope op({tag(c.id),"ui","increment"});
    if (app::foreground() != c.id || !c.buffer.handle) {
        op.result = ESP_ERR_INVALID_STATE;
        return;
    }
    ++value(c);
    lv_label_set_text_fmt(c.counter,"Count   %u",unsigned(value(c)));
}

esp_err_t start_client(app::Id id, void *context)
{
    auto &c = *static_cast<Client *>(context);
    c.id = id;
    trace::Scope allocate({tag(id),"resources","test_alloc"},c.parent);
    void *data = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) return allocate.result = ESP_ERR_NO_MEM;
    allocate.result = app::track(id,c.buffer,data,release_buffer,bytes);
    if (allocate.result != ESP_OK) {
        heap_caps_free(data);
        return allocate.result;
    }
    // The root owns all widgets. Reverse drain destroys them before the data.
    auto *page = lv_obj_create(lv_screen_active());
    if (!page) return allocate.result = ESP_ERR_NO_MEM;
    allocate.result = app::track(id,c.view,page,release_view);
    if (allocate.result != ESP_OK) {
        lv_obj_delete(page);
        return allocate.result;
    }
    lv_obj_remove_style_all(page);
    lv_obj_set_pos(page,0,statusbar::height);
    lv_obj_set_size(page,gesture::width,statusbar::content_height);
    lv_obj_remove_flag(page,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(page,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(page,lv_color_hex(0x102333),0);
    lv_obj_set_style_bg_opa(page,LV_OPA_COVER,0);
    lv_obj_set_style_text_font(page,&lv_font_montserrat_20,0);
    lv_obj_set_style_text_color(page,lv_color_hex(0xe5f2f4),0);
    auto *title = lv_label_create(page);
    c.counter = lv_label_create(page);
    auto *hint = lv_label_create(page);
    auto *button = lv_button_create(page);
    auto *caption = button ? lv_label_create(button) : nullptr;
    auto *toggle = lv_button_create(page);
    auto *setting = toggle ? lv_label_create(toggle) : nullptr;
    if (!title || !c.counter || !hint || !caption || !setting ||
        !lv_obj_add_event_cb(toggle,mode,LV_EVENT_CLICKED,&c) ||
        !lv_obj_add_event_cb(button,increment,LV_EVENT_CLICKED,&c))
        return allocate.result = ESP_ERR_NO_MEM;
    lv_obj_set_pos(toggle,664,330);
    lv_obj_set_size(toggle,300,72);
    lv_label_set_text_static(setting,modes[0]);
    lv_obj_center(setting);
    lv_label_set_text_static(title,titles[&c-clients]);
    lv_obj_set_pos(title,60,60);
    lv_obj_set_style_text_color(title,lv_color_hex(0x5cd8bb),0);
    lv_label_set_text_static(c.counter,"Count   0");
    lv_obj_set_pos(c.counter,60,230);
    lv_label_set_text_static(hint,"64 KiB PSRAM     /     Swipe up to pause. Hold to view apps.");
    lv_obj_set_pos(hint,60,454);
    lv_obj_set_pos(button,664,196);
    lv_obj_set_size(button,300,104);
    lv_label_set_text_static(caption,"Add 1");
    lv_obj_center(caption);
    return ESP_OK;
}

esp_err_t pause_client(app::Id, void *context)
{
    auto &c = *static_cast<Client *>(context);
    if (root(c)) lv_obj_add_flag(root(c),LV_OBJ_FLAG_HIDDEN);
    return ESP_OK;
}

esp_err_t stop_client(app::Id id, void *context)
{
    auto &c = *static_cast<Client *>(context);
    if (inject(c,Fault::Stop)) return ESP_FAIL;
    return pause_client(id,context);
}

esp_err_t resume_client(app::Id, void *context)
{
    auto &c = *static_cast<Client *>(context);
    if (!root(c) || !c.buffer.handle) return ESP_ERR_INVALID_STATE;
    lv_obj_remove_flag(root(c),LV_OBJ_FLAG_HIDDEN);
    return ESP_OK;
}
}

const char *tag(app::Id id)
{
    auto *c = find(id);
#ifndef P4_SIM
    if (maps::owns(id)) return "map";
#endif
    return c ? tags[c-clients] : "app";
}

bool preview(app::Id id, uint32_t &out)
{
    auto *c = find(id);
    if (!c || !c->buffer.handle) return false;
    out = value(*c);
    return true;
}

esp_err_t launch(uint32_t parent)
{
    for (size_t i = 0; i < app::capacity; ++i) {
        auto &c = clients[i];
        if (c.id) continue;
        trace::Scope start({tags[i],"lifecycle","app_start"},parent);
        c.parent = start.id();
        app::Id id{};
        start.result = app::start({titles[i],&c,start_client,pause_client,resume_client,stop_client},id);
        if (start.result != ESP_OK) {
            app::Info info{};
            if (!app::query(id,info)) c = {};
            auto audit = trace::begin({tags[i],"resources","close_audit"},start.id());
            trace::finish(audit,info.cleanup_error,int32_t(info.count));
        }
        return start.result;
    }
    return ESP_ERR_NO_MEM;
}

esp_err_t finish(app::Id id, uint32_t parent)
{
    auto *c = find(id);
    const auto *name = tag(id);
    trace::Scope close({name,"lifecycle","close"},parent);
    auto audit = trace::begin({name,"resources","close_audit"},close.id());
    close.result = app::end(id);
    app::Info info{};
    const bool retained = app::query(id,info);
    if (retained && close.result == ESP_OK) close.result = ESP_ERR_INVALID_STATE;
    if (retained) {
        auto failed = trace::begin({name,"resources","cleanup_failed"},close.id());
        trace::finish(failed,close.result,int32_t(info.count));
    }
    if (c && !retained) *c = {};
    trace::finish(audit,close.result,int32_t(info.count));
    return close.result;
}

esp_err_t shutdown()
{
    for (auto &c : clients) {
        if (!c.id) continue;
        c.fault = Fault::Normal;
        const auto result = finish(c.id,0);
        if (result != ESP_OK) return result;
    }
    return ESP_OK;
}
}
