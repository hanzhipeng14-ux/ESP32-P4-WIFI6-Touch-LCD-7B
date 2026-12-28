#include "gesture.hpp"
#include "v2_gesture.hpp"
#include "v2_trace.hpp"

namespace v2::gesture {
namespace {
Swipe swipe;
Desktop callbacks{};
lv_obj_t *zone;
lv_timer_t *dispatch;
Action pending;
trace::Operation operation{};
bool owned;
bool touching, first_point;

void deliver(lv_timer_t *timer)
{
    lv_timer_pause(timer);
    const Action action = pending;
    pending = Action::None;
    if (action == Action::None) return;
    if (action == Action::Cancel) {
        operation.tag.name = "gesture_cancel";
        trace::finish(operation, ESP_OK);
        return;
    }
    const bool manager = action == Action::Manager;
    operation.tag.name = manager ? "swipe_hold" : "swipe_home";
    const auto result = (manager ? callbacks.manager : callbacks.home)(operation.id);
    trace::finish(operation, result);
}

void queue_action(Action action)
{
    if (action == Action::None || pending != Action::None) return;
    pending = action;
    lv_timer_resume(dispatch);
    lv_timer_ready(dispatch);
}

void pointer(lv_event_t *event)
{
    const auto code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESS_LOST) {
        queue_action(swipe.cancel());
        owned = false;
        return;
    }
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED)
        return;
    auto *input = lv_event_get_indev(event);
    if (!input || lv_indev_get_type(input) != LV_INDEV_TYPE_POINTER) return;
    lv_point_t p;
    lv_indev_get_point(input, &p);
    const auto now = lv_tick_get();
    if (code == LV_EVENT_PRESSED) {
        if (!first_point || pending != Action::None || owned) return;
        first_point = false;
        owned = true;
        swipe.press(p.x, p.y, now, false);
        operation = trace::begin({"system","gesture","swipe"});
        return;
    }
    if (!owned) return;
    const bool released = code == LV_EVENT_RELEASED;
    const auto action = swipe.update(p.x, p.y, now, released);
    if (released || action != Action::None) owned = false;
    if (!released && action != Action::None) lv_indev_wait_release(input);
    queue_action(action);
}
}

void contact(uint8_t count, bool error)
{
    // A press which originated on an application control cannot be claimed
    // later by the strip, even if LVGL changes its target while dragging.
    first_point = !error && !touching && count == 1;
    touching = error || count != 0;
    if (!owned || (!error && count <= 1)) return;
    owned = false;
    queue_action(swipe.cancel());
}

void detach()
{
    if (dispatch) lv_timer_delete(dispatch);
    if (owned || pending != Action::None) {
        operation.tag.name = "gesture_cancel";
        trace::finish(operation, ESP_ERR_INVALID_STATE);
    }
    dispatch = nullptr;
    owned = false;
    pending = Action::None;
    swipe = {};
    if (zone) lv_obj_delete(zone);
    zone = nullptr;
    touching = first_point = false;
    callbacks = {};
}

esp_err_t attach(lv_display_t *display, const Desktop &hooks)
{
    if (zone || !hooks.home || !hooks.manager || !hooks.shutdown) return ESP_ERR_INVALID_STATE;
    callbacks = hooks;
    zone = lv_obj_create(lv_display_get_layer_top(display));
    if (!zone) return ESP_ERR_NO_MEM;
    lv_obj_remove_style_all(zone);
    lv_obj_set_pos(zone,0,edge);
    lv_obj_set_size(zone,width,strip);
    lv_obj_add_flag(zone,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK));
    lv_obj_remove_flag(zone,lv_obj_flag_t(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE));
    auto *bar = lv_obj_create(zone);
    dispatch = lv_timer_create(deliver,1,nullptr);
    if (!bar || !dispatch || !lv_obj_add_event_cb(zone,pointer,LV_EVENT_ALL,nullptr)) {
        detach();
        return ESP_ERR_NO_MEM;
    }
    lv_timer_pause(dispatch);
    lv_obj_remove_style_all(bar);
    lv_obj_remove_flag(bar,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_size(bar,144,5);
    lv_obj_set_pos(bar,696,22);
    lv_obj_set_style_radius(bar,3,0);
    lv_obj_set_style_bg_color(bar,lv_color_hex(0x9fb6c7),0);
    lv_obj_set_style_bg_opa(bar,LV_OPA_COVER,0);
    return ESP_OK;
}
}
