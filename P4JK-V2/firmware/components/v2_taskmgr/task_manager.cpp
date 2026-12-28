#include "v2_taskmgr.hpp"
#include "v2_diagnostics.hpp"
#include "v2_gesture.hpp"
#include "v2_app.hpp"
#include "v2_trace.hpp"
#include "lvgl.h"

namespace v2::taskmgr {
namespace {
lv_obj_t *panel;

esp_err_t desktop(uint32_t parent)
{
    const auto result = leave_settings(parent);
    if (result != ESP_OK) return result;
    const auto id = app::foreground();
    if (!id) return ESP_OK;
    trace::Scope op({"system","manager","app_suspend"},parent);
    op.result = app::suspend(id);
    return op.result;
}

esp_err_t failure(uint32_t parent, esp_err_t result)
{
    trace::Scope issue({"system","manager","switch_failed"},parent);
    issue.result = result;
    navigation_error();
    return result;
}

void close_panel(uint32_t parent)
{
    if (!panel) return;
    trace::Scope op({"system","manager","manager_close"},parent);
    lv_obj_delete(panel);
    panel = nullptr;
    manager_visible(false);
}

void return_home(lv_event_t *)
{
    trace::Scope click({"system","manager","manager_home"});
    click.result = home(click.id());
}

lv_obj_t *label(lv_obj_t *root, int x, int y, const char *text)
{
    auto *obj = lv_label_create(root);
    if (obj) {
        lv_obj_set_pos(obj,x,y);
        lv_label_set_text_static(obj,text);
    }
    return obj;
}

const char *state_name(app::State state)
{
    switch (state) {
        case app::State::Foreground: return "Foreground";
        case app::State::Suspended: return "Suspended";
        case app::State::CleanupFailed: return "Cleanup failed";
        default: return "Busy";
    }
}

bool build(lv_obj_t *root, lv_obj_t **names, lv_obj_t **details, size_t count)
{
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root,gesture::width,gesture::edge);
    lv_obj_set_pos(root,0,0);
    lv_obj_add_flag(root,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(root,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root,lv_color_hex(0x102333),0);
    lv_obj_set_style_bg_opa(root,LV_OPA_COVER,0);
    lv_obj_set_style_text_font(root,&lv_font_montserrat_20,0);
    lv_obj_set_style_text_color(root,lv_color_hex(0xe5f2f4),0);
    auto *title = label(root,44,44,"Running apps");
    if (!title) return false;
    lv_obj_set_style_text_color(title,lv_color_hex(0x5cd8bb),0);
    if (!count && !label(root,393,252,"No running apps")) return false;
    for (size_t i = 0; i < count; ++i) {
        const int y = 124 + int(i)*80;
        names[i] = label(root,44,y,"");
        details[i] = label(root,400,y,"");
        if (!names[i] || !details[i]) return false;
        lv_obj_set_width(names[i],335);
        lv_label_set_long_mode(names[i],LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    }
    auto *button = lv_button_create(root);
    if (!button) return false;
    lv_obj_set_size(button,180,66);
    lv_obj_set_pos(button,806,464);
    auto *caption = label(button,0,0,"Home");
    if (!caption) return false;
    lv_obj_center(caption);
    return lv_obj_add_event_cb(button,return_home,LV_EVENT_CLICKED,nullptr) != nullptr;
}
}

esp_err_t home(uint32_t parent)
{
    if (panel) {
        close_panel(parent);
        return ESP_OK;
    }
    const auto result = desktop(parent);
    return result == ESP_OK ? ESP_OK : failure(parent,result);
}

esp_err_t open(uint32_t parent)
{
    if (panel) return ESP_OK;
    trace::Scope op({"system","manager","manager_open"},parent);
    // Allocate the complete overlay before changing the foreground application.
    auto *root = lv_obj_create(lv_layer_top());
    lv_obj_t *names[app::capacity]{}, *details[app::capacity]{};
    const size_t count = app::list(nullptr,0);
    if (!root || !build(root,names,details,count)) {
        if (root) lv_obj_delete(root);
        op.result = failure(op.id(),ESP_ERR_NO_MEM);
        return op.result;
    }
    op.result = desktop(op.id());
    if (op.result != ESP_OK) {
        lv_obj_delete(root);
        return failure(op.id(),op.result);
    }
    app::Info items[app::capacity]{};
    const size_t current = app::list(items,app::capacity);
    for (size_t i = 0; i < count && i < current; ++i) {
        const auto &item = items[i];
        lv_label_set_text_static(names[i],item.name);
        lv_label_set_text_fmt(details[i],"%s    %u resources    %u B",
                              state_name(item.state),unsigned(item.count),unsigned(item.bytes));
    }
    panel = root;
    manager_visible(true);
    return ESP_OK;
}

void shutdown() { close_panel(0); }
}
