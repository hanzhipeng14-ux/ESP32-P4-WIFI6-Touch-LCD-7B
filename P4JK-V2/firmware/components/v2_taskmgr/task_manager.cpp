#include "v2_taskmgr.hpp"
#include "v2_statusbar.hpp"
#include "v2_diagnostics.hpp"
#include "v2_gesture.hpp"
#include "v2_app.hpp"
#include "v2_trace.hpp"
#include "lvgl.h"
#include "test_app.hpp"
#ifndef P4_SIM
#include "map_app.hpp"
#endif
#include "card_input.hpp"
#include "batch_cleanup.hpp"

namespace v2::taskmgr {
namespace {
lv_obj_t *panel;
struct Widgets {
    lv_obj_t *card, *title, *state, *preview, *resources, *position, *notice;
    lv_obj_t *prev, *next, *restore, *end, *create, *empty;
    lv_obj_t *all, *retry, *home, *hint;
    app::Id selected;
    CardInput input;
};
Widgets ui{};
struct Batch {
    BatchCleanup queue;
    trace::Operation op;
    lv_timer_t *timer;
};
#ifdef P4_SIM
static_assert(sizeof(Batch) <= 160); // x64 pointers and size_t
#else
static_assert(sizeof(Batch) <= 128);
#endif
Batch batch{};

esp_err_t desktop(uint32_t parent)
{
    const auto result = leave_settings(parent);
    if (result != ESP_OK) return result;
    const auto id = app::foreground();
    if (!id) return ESP_OK;
    trace::Scope op({test_app::tag(id),"manager","app_suspend"},parent);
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
    ui = {};
    manager_visible(false,app::list(nullptr,0) != 0);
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

void visible(lv_obj_t *obj, bool show)
{
    if (show) lv_obj_remove_flag(obj,LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(obj,LV_OBJ_FLAG_HIDDEN);
}

// One reusable preview, no framebuffer copies or per-swipe object creation.
void refresh(int step = 0)
{
    app::Info items[app::capacity]{};
    const size_t n = app::list(items,app::capacity);
    bool failures = false;
    for (size_t i = 0; i < n; ++i)
        failures |= items[i].state == app::State::CleanupFailed;
    visible(ui.retry,failures);
    visible(ui.all,n);
    visible(ui.empty,!n);
    visible(ui.card,n);
    visible(ui.prev,n > 1);
    visible(ui.next,n > 1);
    visible(ui.end,n);
    visible(ui.create,n < app::capacity);
    lv_label_set_text_static(ui.notice,"");
    if (!n) {
        ui.selected = 0;
        visible(ui.restore,false);
        lv_label_set_text_static(ui.position,"0 / 4");
        return;
    }
    size_t index = 0;
    for (size_t i = 0; i < n; ++i)
        if (items[i].id == ui.selected) index = i;
    if (step > 0) index = (index+1)%n;
    if (step < 0) index = (index+n-1)%n;
    const auto &item = items[index];
    ui.selected = item.id;
    const bool failed = item.state == app::State::CleanupFailed;
    lv_label_set_text_static(lv_obj_get_child(ui.end,0),failed ? "Retry" : "End");
    lv_label_set_text_static(ui.hint,failed ? "Tap Retry to finish cleanup" :
                             "Tap to restore    /    Swipe up to end");
    visible(ui.restore,item.state == app::State::Suspended);
    lv_label_set_text_fmt(ui.position,"%u / %u",unsigned(index+1),unsigned(n));
    lv_label_set_text_static(ui.title,item.name);
    lv_label_set_text_static(ui.state,item.state == app::State::Suspended ? "PAUSED" :
        item.state == app::State::CleanupFailed ? "CLEANUP FAILED" : "BUSY");
    uint32_t count = 0;
    if (failed) lv_label_set_text_fmt(ui.preview,"Cleanup error %d",int(item.cleanup_error));
    else if (test_app::preview(item.id,count))
        lv_label_set_text_fmt(ui.preview,"Count   %u     /     64 KiB PSRAM",unsigned(count));
    else lv_label_set_text_static(ui.preview,"No preview available");
    lv_label_set_text_fmt(ui.resources,"%u resources    /    %u B registered",
                          unsigned(item.count),unsigned(item.bytes));
}

esp_err_t finish_one(app::Id id, uint32_t parent, bool failed_only)
{
    app::Info item{};
    if (!app::query(id,item)) return ESP_OK;
    const bool retry = item.state == app::State::CleanupFailed;
    trace::Scope op({test_app::tag(id),"manager",retry ? "retry_cleanup" : "end_instance"},parent);
    if (failed_only && !retry) return op.result = ESP_ERR_INVALID_STATE;
    return op.result = test_app::finish(id,op.id());
}

void lock_controls(bool busy)
{
    ui.input.active = false;
    lv_obj_t *controls[] = {ui.card,ui.prev,ui.next,ui.restore,ui.end,ui.create,
                            ui.all,ui.retry,ui.home};
    for (auto *obj : controls) {
        if (busy) lv_obj_add_state(obj,LV_STATE_DISABLED);
        else lv_obj_remove_state(obj,LV_STATE_DISABLED);
    }
}

void complete(esp_err_t result)
{
    if (batch.timer) lv_timer_delete(batch.timer);
    auto summary = trace::begin({"system","manager","batch_complete"},batch.op.id);
    trace::finish(summary,result);
    trace::finish(batch.op,result);
    batch = {};
}

void tick(lv_timer_t *)
{
    auto &queue = batch.queue;
    queue.record(finish_one(queue.ids[queue.next],batch.op.id,queue.retry));
    if (queue.next < queue.total) {
        lv_label_set_text_fmt(ui.notice,"Closing apps   %u / %u",unsigned(queue.next),unsigned(queue.total));
        return;
    }
    if (!queue.failed && !app::list(nullptr,0)) {
        close_panel(batch.op.id);
    } else {
        lock_controls(false);
        if (queue.failed) ui.selected = queue.first_failed;
        refresh();
        lv_label_set_text_fmt(ui.notice,"Closed %u / %u     Failed %u",
            unsigned(queue.total-queue.failed),unsigned(queue.total),unsigned(queue.failed));
    }
    complete(queue.error);
}

void start_batch(bool retry)
{
    batch.op = trace::begin({"system","manager",retry ? "retry_all" : "end_all"});
    batch.queue.collect(retry);
    if (!batch.queue.total) {
        refresh();
        complete(ESP_OK);
        return;
    }
    batch.timer = lv_timer_create(tick,20,nullptr);
    if (!batch.timer) {
        lv_label_set_text_static(ui.notice,"Cannot start cleanup. Try again.");
        complete(ESP_ERR_NO_MEM);
        return;
    }
    lock_controls(true);
    lv_label_set_text_static(ui.notice,"Closing apps...");
}

void perform(Choice choice)
{
    const char *action = choice == Choice::Restore ? "card_restore" :
        choice == Choice::Previous ? "card_prev" : choice == Choice::Next ? "card_next" :
        choice == Choice::End ? "card_end" : "card_cancel";
    trace::Scope op({"system","manager",action});
    if (choice == Choice::Cancel) return;
    if (choice == Choice::Previous || choice == Choice::Next) {
        refresh(choice == Choice::Previous ? -1 : 1);
        return;
    }
    app::Info item{};
    if (!app::query(ui.selected,item)) {
        op.result = ESP_ERR_NOT_FOUND;
        refresh();
        return;
    }
    if (choice == Choice::End) {
        op.result = finish_one(item.id,op.id(),false);
        refresh();
        lv_label_set_text_static(ui.notice,op.result == ESP_OK ?
                                 "App closed" : "Cleanup failed. Tap Retry.");
        return;
    }
    if (item.state != app::State::Suspended) {
        op.result = ESP_ERR_INVALID_STATE;
        lv_label_set_text_static(ui.notice,"Restore unavailable. Check cleanup status.");
        return;
    }
    {
        trace::Scope resume({test_app::tag(item.id),"lifecycle","app_resume"},op.id());
        op.result = resume.result = app::resume(item.id);
    }
    if (op.result == ESP_OK) close_panel(op.id());
    else lv_label_set_text_static(ui.notice,"Unable to restore. Check the app state.");
}

void choose(lv_event_t *event)
{
    if (batch.timer) return;
    auto *target = lv_event_get_target(event);
    if (target == ui.all || target == ui.retry) {
        start_batch(target == ui.retry);
        return;
    }
    if (target == ui.create) {
        trace::Scope click({"system","manager","new_test"});
        click.result = test_app::launch(click.id());
        if (click.result == ESP_OK) close_panel(click.id());
        else {
            refresh();
            lv_label_set_text_static(ui.notice,click.result == ESP_ERR_NO_MEM ?
                                     "No slot or memory available" : "Test app start failed");
        }
    } else if (target == ui.prev) perform(Choice::Previous);
    else if (target == ui.next) perform(Choice::Next);
    else if (target == ui.restore) perform(Choice::Restore);
    else if (target == ui.end) perform(Choice::End);
}

void card_event(lv_event_t *event)
{
    if (batch.timer) return;
    const auto code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESS_LOST && ui.input.active) {
        ui.input.active = false;
        perform(Choice::Cancel);
        return;
    }
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED)
        return;
    auto *input = lv_event_get_indev(event);
    if (!input || lv_indev_get_type(input) != LV_INDEV_TYPE_POINTER) return;
    lv_point_t p;
    lv_indev_get_point(input,&p);
    if (code == LV_EVENT_PRESSED) ui.input.press(p.x,p.y);
    else if (code == LV_EVENT_PRESSING) ui.input.move(p.x,p.y);
    else if (ui.input.active) perform(ui.input.release(p.x,p.y));
}

lv_obj_t *control(lv_obj_t *root, int x, int y, int width, const char *text,
                  uint32_t color, lv_event_cb_t callback = choose)
{
    auto *button = lv_button_create(root);
    if (!button) return nullptr;
    lv_obj_set_size(button,width,64);
    lv_obj_set_pos(button,x,y);
    lv_obj_set_style_bg_color(button,lv_color_hex(color),0);
    auto *caption = label(button,0,0,text);
    if (!caption || !lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,nullptr))
        return nullptr;
    lv_obj_center(caption);
    return button;
}

bool build(lv_obj_t *root)
{
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root,gesture::width,statusbar::content_height);
    lv_obj_set_pos(root,0,statusbar::height);
    lv_obj_add_flag(root,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(root,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root,lv_color_hex(0x102333),0);
    lv_obj_set_style_bg_opa(root,LV_OPA_COVER,0);
    lv_obj_set_style_text_font(root,&lv_font_montserrat_20,0);
    lv_obj_set_style_text_color(root,lv_color_hex(0xe5f2f4),0);
    auto *title = label(root,44,38,"Running apps");
    ui.empty = label(root,290,250,"No running apps");
    ui.notice = label(root,44,478,"");
    ui.position = label(root,670,38,"");
    ui.card = lv_obj_create(root);
    if (!title || !ui.empty || !ui.notice || !ui.position || !ui.card) return false;
    lv_obj_set_style_text_color(title,lv_color_hex(0x5cd8bb),0);
    lv_obj_remove_style_all(ui.card);
    lv_obj_set_pos(ui.card,44,102);
    lv_obj_set_size(ui.card,688,358);
    lv_obj_set_style_bg_color(ui.card,lv_color_hex(0x1c4059),0);
    lv_obj_set_style_bg_opa(ui.card,LV_OPA_COVER,0);
    lv_obj_set_style_radius(ui.card,24,0);
    lv_obj_set_style_text_color(ui.card,lv_color_hex(0xe5f2f4),0);
    lv_obj_remove_flag(ui.card,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ui.card,LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_flag(ui.card,LV_OBJ_FLAG_CLICKABLE);
    ui.title = label(ui.card,36,34,"");
    ui.state = label(ui.card,420,34,"");
    ui.preview = label(ui.card,36,130,"");
    ui.resources = label(ui.card,36,190,"");
    auto *hint = ui.hint = label(ui.card,36,290,"Tap to restore    /    Swipe up to end");
    if (!ui.title || !ui.state || !ui.preview || !ui.resources || !hint) return false;
    lv_obj_set_width(ui.title,360);
    lv_label_set_long_mode(ui.title,LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_set_style_text_color(ui.state,lv_color_hex(0x5cd8bb),0);
    lv_obj_set_style_text_color(hint,lv_color_hex(0xb0c7d9),0);
    if (!lv_obj_add_event_cb(ui.card,card_event,LV_EVENT_ALL,nullptr)) return false;
    ui.create = control(root,768,8,220,"New Test",0x146b62);
    ui.prev = control(root,768,81,104,"Prev",0x28506a);
    ui.next = control(root,884,81,104,"Next",0x28506a);
    ui.restore = control(root,768,154,220,"Restore",0x166797);
    ui.end = control(root,768,227,220,"End",0xa63b42);
    ui.all = control(root,768,300,220,"End All",0xa63b42);
    ui.retry = control(root,768,373,220,"Retry All",0x89551c);
    ui.home = control(root,768,446,220,"Home",0x28506a,return_home);
    return ui.create && ui.prev && ui.next && ui.restore && ui.end &&
           ui.all && ui.retry && ui.home;
}
}

#ifndef P4_SIM
esp_err_t launch_map(uint32_t parent)
{
    if (panel || batch.timer || app::foreground()) return ESP_ERR_INVALID_STATE;
    const auto result=maps::launch(parent);
    manager_visible(false,app::list(nullptr,0)!=0);
    return result;
}
#endif

bool foreground() { return app::foreground()!=0; }

esp_err_t launch(uint32_t parent)
{
    if (panel || batch.timer || app::foreground()) return ESP_ERR_INVALID_STATE;
    const auto result = test_app::launch(parent);
    manager_visible(false,app::list(nullptr,0) != 0);
    return result;
}

esp_err_t home(uint32_t parent)
{
    if (batch.timer) return ESP_ERR_INVALID_STATE;
    statusbar::show();
    if (panel) {
        close_panel(parent);
        return ESP_OK;
    }
    const auto result = desktop(parent);
    return result == ESP_OK ? ESP_OK : failure(parent,result);
}

esp_err_t open(uint32_t parent)
{
    if (batch.timer) return ESP_ERR_INVALID_STATE;
    if (panel) return ESP_OK;
    trace::Scope op({"system","manager","manager_open"},parent);
    // Allocate the complete overlay before changing the foreground application.
    auto *root = lv_obj_create(lv_layer_top());
    ui.selected = app::foreground();
    if (!root || !build(root)) {
        ui = {};
        if (root) lv_obj_delete(root);
        op.result = failure(op.id(),ESP_ERR_NO_MEM);
        return op.result;
    }
    op.result = desktop(op.id());
    if (op.result != ESP_OK) {
        lv_obj_delete(root);
        ui = {};
        return failure(op.id(),op.result);
    }
    statusbar::show();
    panel = root;
    manager_visible(true,false);
    refresh();
    return ESP_OK;
}

esp_err_t shutdown()
{
    if (batch.timer) {
        complete(ESP_ERR_INVALID_STATE);
        lock_controls(false);
        refresh();
    }
#ifndef P4_SIM
    const auto map_result=maps::shutdown();
    if (map_result!=ESP_OK) return map_result;
#endif
    const auto result = test_app::shutdown();
    if (result == ESP_OK) {
        close_panel(0);
        manager_visible(false,app::list(nullptr,0) != 0);
    }
    if (result != ESP_OK && panel) refresh();
    return result;
}
}
