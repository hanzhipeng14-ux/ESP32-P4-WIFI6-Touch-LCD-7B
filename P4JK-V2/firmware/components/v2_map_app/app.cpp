#include "map_app.hpp"
#include "map_render.hpp"
#include "v2_app.hpp"
#include "v2_trace.hpp"
#include "Detection.hpp"
#include "esp_heap_caps.h"
#include <new>
namespace v2::maps {
namespace {
struct Session {
    Cache cache;
    View view;
    lv_timer_t *timer{};
    bool receiver{},paused{},restart{};
};
Lease registered;
app::Id current{};
uint32_t source{};
Session *session() { return static_cast<Session *>(registered.handle); }
void retry(lv_event_t *);
void tick(lv_timer_t *);
void stop_gps(Session &s)
{
    if (s.receiver) {
        trace::Scope t({"map","gps","map_gps_stop"},s.cache.parent);
        sensors::detect_close();
        s.receiver=false;
    }
}
void discard(Session &s)
{
    if (!s.view.page && !s.timer && !s.receiver && !s.cache.slots[0].pixels) return;
    trace::Scope free({"map","cache","map_free"},s.cache.parent);
    s.view.destroy();
    clear(s.cache);
    stop_gps(s);
    if (s.timer) { lv_timer_delete(s.timer); s.timer=nullptr; }
}
esp_err_t release(void *handle)
{
    auto *s=static_cast<Session *>(handle);
    discard(*s);
    s->~Session();
    heap_caps_free(s);
    current=0;
    return ESP_OK;
}
esp_err_t show(Session &s,uint32_t parent)
{
    trace::Scope t({"map","render","map_open"},parent);
    s.cache.~Cache();
    new(&s.cache) Cache{};
    s.cache.parent=t.id();
    s.paused=s.restart=false;
    if (!s.view.create(retry) || !(s.timer=lv_timer_create(tick,40,&s))) {
        s.cache.done=true;
        discard(s);
        return t.result=ESP_ERR_NO_MEM;
    }
    {
        trace::Scope gps({"map","gps","map_receiver"},t.id());
        s.receiver=sensors::detect_open(gps.id(),true);
        if (!s.receiver) gps.result=ESP_ERR_INVALID_STATE;
    }
    t.result=start(s.cache);
    if (t.result) discard(s);
    return t.result;
}
void tick(lv_timer_t *timer)
{
    auto &s=*static_cast<Session *>(lv_timer_get_user_data(timer));
    if (s.paused || s.restart) {
        if (!s.cache.done) {
            if (s.restart && s.view.line[0]) {
                lv_label_set_text_static(s.view.info,"正在停止上次加载");
                s.view.line[0]=0;
            }
            return;
        }
        const bool again=s.restart;
        discard(s);
        if (again && show(s,source)!=ESP_OK) {
            s.paused=true;
            app::suspend(current);
        }
        return;
    }
    s.view.update(s.cache);
    if (s.cache.count || s.cache.done) stop_gps(s);
    if (s.cache.done && (s.view.failed || s.view.shown==s.cache.ready))
        lv_timer_pause(timer);
}
void retry(lv_event_t *)
{
    auto &s=*session();
    trace::Scope t({"map","ui","map_retry"},s.cache.parent);
    if (s.restart || s.paused) { t.result=ESP_ERR_INVALID_STATE; return; }
    s.cache.cancel=true;
    source=t.id();
    s.restart=true;
    lv_timer_resume(s.timer);
}
esp_err_t open(app::Id id,void *)
{
    trace::Scope t({"map","resources","map_alloc"},source);
    void *mem=heap_caps_malloc(sizeof(Session),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (!mem) return t.result=ESP_ERR_NO_MEM;
    auto *s=new(mem) Session{};
    s->cache.done=true;
    t.result=app::track(id,registered,s,release,sizeof(Session));
    if (t.result) { s->~Session(); heap_caps_free(mem); return t.result; }
    current=id;
    return t.result=show(*s,t.id());
}
esp_err_t pause(app::Id,void *)
{
    auto *s=session();
    if (!s) return ESP_OK;
    s->paused=true;
    s->restart=false;
    s->cache.cancel=true;
    stop_gps(*s);
    if (s->view.page) lv_obj_add_flag(s->view.page,LV_OBJ_FLAG_HIDDEN);
    if (s->cache.done) discard(*s);
    return ESP_OK;
}
esp_err_t restore(app::Id,void *)
{
    auto &s=*session();
    if (!s.cache.done) {
        s.paused=false;
        if (s.view.page) lv_obj_remove_flag(s.view.page,LV_OBJ_FLAG_HIDDEN);
        s.restart=true;
        return ESP_OK;
    }
    discard(s);
    return show(s,source);
}
esp_err_t stop(app::Id id,void *p)
{
    pause(id,p);
    return session() && !session()->cache.done ? ESP_ERR_INVALID_STATE : ESP_OK;
}
}
bool owns(uint64_t id) { return id && current==id; }
esp_err_t launch(uint32_t parent)
{
    trace::Scope t({"map","lifecycle",current?"app_resume":"app_start"},parent);
    source=t.id();
    if (current) return t.result=app::resume(current);
    app::Id id{};
    return t.result=app::start({"Map",&registered,open,pause,restore,stop},id);
}
esp_err_t shutdown()
{
    return current?app::end(current):ESP_OK;
}
}
