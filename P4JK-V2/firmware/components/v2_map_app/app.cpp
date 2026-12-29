#include "map_app.hpp"
#include "map_config.hpp"
#include "map_render.hpp"
#include "v2_app.hpp"
#include "v2_trace.hpp"
#include "Detection.hpp"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <new>
#include <cmath>
#include "v2_gesture.hpp"
#include "navigation.hpp"
namespace v2::maps {
namespace {
constexpr bool auto_return(uint32_t elapsed,bool moving,bool touching)
{
    return elapsed>=8000 && moving && !touching;
}
static_assert(!auto_return(7999,true,false) && auto_return(8000,true,false));
static_assert(!auto_return(9000,false,false) && !auto_return(9000,true,true));
struct Session {
    Style selected{};
    Cache cache;
    View view;
    lv_timer_t *timer{};
    Navigation nav;
    Camera target=project(116.3974,39.9093,zoom);
    bool dirty{},force{},follow=true;
    uint32_t planned{},changed{},poll{},receiver_try{};
    int fix_state{-1};
    uint32_t browse{},motion_start{};
    int64_t first_sample{},slow_since{};
    Camera filtered{};
    int forward_x{},forward_y{};
    bool tracking{},moving{},filtered_valid{};
    bool receiver{},paused{},restart{};
};
Lease registered;
app::Id current{};
uint32_t source{};
Session *session() { return static_cast<Session *>(registered.handle); }
void retry(lv_event_t *);
void locate(lv_event_t *);
void refresh(Session &s)
{
    s.cache.cancel=true;
    ++s.cache.activity;
    s.dirty=true;
    s.changed=lv_tick_get();
}
void touch(int n,int x,int y,int u,int v)
{
    auto *s=session();
    if (!s || s->paused || s->restart) return;
    bool moving=s->nav.drag || s->nav.pinch;
    bool commit=s->nav.input(n,x,y,u,v,s->target,s->cache.parent,s->view.cs,s->view.sn);
    if (moving && !s->nav.active) ++s->cache.activity;
    s->cache.touching=s->nav.active;
    if (moving || s->nav.drag || s->nav.pinch)
        s->cache.labels_after=uint32_t(esp_timer_get_time()/1000)+350;
    if (commit) {
        s->browse=lv_tick_get();
        s->follow=false;
        s->forward_x=s->forward_y=0;
        trace::Scope pause({"map","gps","map_browse"},s->cache.parent);
        s->view.mode="手动浏览";
        s->dirty=true;
        s->changed=lv_tick_get()-120;
    } else if (moving && !s->nav.active) {
        s->dirty=true; // Cancelled gestures return to the original camera.
        s->changed=lv_tick_get()-120;
    }
}
void choose_layer(lv_event_t *event)
{
    auto *s=session();
    if (!s || s->paused || s->restart || s->nav.active) return;
    for (unsigned i=0;i<3;++i) {
        if (lv_event_get_target(event)!=s->view.layers[i]) continue;
        trace::Scope pick({"map","ui",i==0?"map_vec":i==1?"map_img":"map_ter"},s->cache.parent);
        if (s->selected==Style(i)) return;
        s->selected=Style(i);
        s->view.highlight(s->selected);
        s->force=true;
        refresh(*s);
        s->changed=lv_tick_get()-120;
        return;
    }
}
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
    s.view.destroy(s.cache);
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
    if (!s.view.create(retry,locate,choose_layer) || !(s.timer=lv_timer_create(tick,30,&s))) {
        s.cache.done=true;
        discard(s);
        return t.result=ESP_ERR_NO_MEM;
    }
    {
        trace::Scope gps({"map","gps","map_receiver"},t.id());
        s.receiver=sensors::detect_open(gps.id(),true);
        if (!s.receiver) gps.result=ESP_ERR_INVALID_STATE;
    }
    s.cache.rotate=course_up(t.id());
    if (s.cache.rotate && heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<14*1024*1024) {
        trace::Scope low({"map","render","map_dir_low"},t.id());
        low.result=ESP_ERR_NO_MEM;
        s.cache.rotate=false;
    }
    s.cache.style=s.selected;
    s.view.highlight(s.selected);
    gesture::observer=touch;
    s.nav={};
    s.slow_since=0;
    s.tracking=s.moving=s.filtered_valid=false;
    s.forward_x=s.forward_y=0;
    s.planned=0;
    s.receiver_try=lv_tick_get();
    s.poll=s.receiver_try-300;
    s.fix_state=-1;
    s.view.mode=s.follow?"等待定位":"手动浏览";
    s.dirty=true;
    s.changed=lv_tick_get();
    return t.result;
}
void follow(Session &s)
{
    if (!s.receiver && lv_tick_elaps(s.receiver_try)>=2000) {
        s.receiver_try=lv_tick_get();
        trace::Scope gps({"map","gps","map_receiver"},s.cache.parent);
        s.receiver=sensors::detect_open(gps.id(),true);
        if (!s.receiver) gps.result=ESP_ERR_INVALID_STATE;
    }
    auto p=sensors::position();
    bool live=s.receiver && p.known && p.state>=3 && p.state<=5;
    int mode=live?2:p.known?1:0;
    Camera fix=p.known?project(p.last.lon/1e7,p.last.lat/1e7,s.target.z):Camera{};
    int heading=-1;
    sensors::Snapshot sample{};
    const bool valid=live && sensors::read(sensors::gps,esp_timer_get_time()/1000,sample) &&
        sample.state==sensors::State::Valid;
    if (valid && (sample.valid&sensors::Course) && sample.values.course_deg>=0 &&
        sample.values.course_deg<=360) heading=int(std::round(sample.values.course_deg))%360;
    const bool measured=valid && (sample.valid&sensors::Speed) &&
        std::isfinite(sample.values.speed_mps) && sample.values.speed_mps>=0;
    const float speed=measured?sample.values.speed_mps:0;
    // Parking and map idleness advance independently. Stale speed cannot prove a stop.
    if (!measured || speed>=3.0f/3.6f) s.slow_since=0;
    else if (!s.slow_since) s.slow_since=sample.sample_ms;
    s.cache.disk.driving=measured && (!s.slow_since || sample.sample_ms-s.slow_since<180000);
    if (!(speed>=(s.moving?0.6f:1.0f))) {
        s.tracking=s.moving=false;
    } else if (!s.tracking) {
        s.tracking=true;
        s.motion_start=lv_tick_get();
        s.first_sample=sample.sample_ms;
    } else if (lv_tick_elaps(s.motion_start)>=1000 && sample.sample_ms>s.first_sample) {
        s.moving=true;
    }
    // Filter only the displayed point. Never feed smoothed coordinates back to GPS.
    if (live && s.filtered_valid && s.filtered.z==fix.z) {
        double dx=std::remainder(fix.x-s.filtered.x,1.0),dy=fix.y-s.filtered.y;
        double distance=std::hypot(dx,dy)*world(fix.z);
        if (distance<180) {
            double k=(!s.moving && distance<2)?0.0:distance<=0.5?1.0:0.55;
            fix.x=s.filtered.x+k*dx;
            fix.x-=std::floor(fix.x);
            fix.y=s.filtered.y+k*dy;
        }
    }
    s.filtered=fix;
    s.filtered_valid=live;
    s.view.locate(s.nav.active?s.nav.preview:s.target,mode,fix,heading,s.cache.parent);
    if (!s.follow) {
        if (!auto_return(lv_tick_elaps(s.browse),s.moving,s.nav.active)) return;
        trace::Scope resume({"map","gps","map_auto_follow"},s.cache.parent);
        s.follow=true;
        s.fix_state=-1;
    }
    if (s.nav.active || (mode==s.fix_state && !live)) return;
    if (s.cache.rotate && s.moving && heading>=0) {
        int delta=(heading-s.view.bearing+540)%360-180;
        if (std::abs(delta)>=4) {
            trace::Scope turn({"map","gps","map_turn"},s.cache.parent);
            s.view.orient(heading%360);
            s.nav.redraw=true;
        }
    }
    Camera next=p.known?fix:project(116.3974,39.9093,s.target.z);
    s.forward_x=s.forward_y=0;
    if (s.moving && heading>=0) {
        // North-up: reserve space along the course, not always towards north.
        const double angle=(s.cache.rotate?s.view.bearing:heading)*0.017453292519943295;
        const double east=std::sin(angle),south=-std::cos(angle);
        const double lead=std::fmin(110.0,36.0+speed*3.0);
        next=move(fix,int(std::round(east*lead)),int(std::round(south*lead)),0,0,fix.z);
        if (std::abs(east)>=std::abs(south)) s.forward_x=east>0?1:-1;
        else s.forward_y=south>0?1:-1;
    }
    if (mode==s.fix_state) {
        if (s.dirty) return;
        double dx=std::remainder(next.x-s.target.x,1.0)*world(next.z);
        double dy=(next.y-s.target.y)*world(next.z);
        const double distance=std::hypot(dx,dy);
        if (distance<(s.moving?2:8)) return;
        if (distance<240 && distance>6) {
            next.x=s.target.x+0.45*dx/world(next.z);
            next.x-=std::floor(next.x);
            next.y=s.target.y+0.45*dy/world(next.z);
        }
        // Reposition an already packed sheet without cancelling a download.
        if (s.view.covers(s.cache,next) || (s.cache.rotate && s.cache.count &&
            s.cache.camera.z==next.z &&
            std::abs(std::remainder(next.x-s.cache.camera.x,1.0)*world(next.z))<24 &&
            std::abs((next.y-s.cache.camera.y)*world(next.z))<24)) {
            s.target=next;
            s.nav.redraw=true;
            return;
        }
        if (!s.cache.done) return;
    }
    trace::Scope t({"map","gps","map_position"},s.cache.parent);
    if (!p.known) t.result=ESP_ERR_NOT_FOUND;
    s.view.mode=live?(s.cache.rotate?"航向跟随":"GPS 跟随"):p.known?"上次位置":"北京示例区";
    s.fix_state=mode;
    if (next.x!=s.target.x || next.y!=s.target.y) {
        s.target=next;
        s.nav.redraw=true;
        refresh(s);
    }
}
void tick(lv_timer_t *timer)
{
    auto &s=*static_cast<Session *>(lv_timer_get_user_data(timer));
    if (s.paused || s.restart) {
        if (!s.cache.done || s.cache.service) {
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
    if (s.cache.rotate && s.cache.done && !s.nav.active &&
        (s.cache.step==Step::Memory || s.view.failed)) {
        trace::Scope low({"map","render","map_dir_low"},s.cache.parent);
        low.result=ESP_ERR_NO_MEM;
        s.cache.rotate=false;
        s.view.orient(0);
        s.fix_state=-1;
        s.nav.redraw=true;
        refresh(s);
    }
    if (lv_tick_elaps(s.poll)>=250) { s.poll=lv_tick_get(); follow(s); }
    auto &c=s.cache;
    const bool moving=s.nav.active && (s.nav.drag || s.nav.pinch);
    const Camera goal=moving?s.nav.preview:s.target;
    const Camera from=c.count?c.camera:s.target;
    const int dx=int(std::round(std::remainder(goal.x-from.x,1.0)*world(goal.z)));
    const int dy=int(std::round((goal.y-from.y)*world(goal.z)));
    bool zooming=goal.z!=from.z;
    bool early=moving && (zooming || ((std::abs(dx)>=64 || std::abs(dy)>=64) &&
                                      lv_tick_elaps(s.planned)>=150));
    bool settle=!s.nav.active && s.dirty && lv_tick_elaps(s.changed)>=120;
    // Do not abandon an unfinished batch for a sub-tile move covering the same grid.
    if (early && !zooming && c.count && !c.cancel && !c.done && !s.force) {
        auto origin=[](double value,int half) {
            return int(std::floor((std::round(value)-half)/side));
        };
        double w=world(goal.z);
        auto same_span=[&](double a,double b,int half) {
            return origin(a*w,half)==origin(b*w,half) && origin(a*w,1-half)==origin(b*w,1-half);
        };
        if (same_span(from.x,goal.x,512) && same_span(from.y,goal.y,278)) early=false;
    }
    if (early || settle) {
        bool same=c.count && !zooming && !dx && !dy && !c.cancel && !s.force;
        if (same || (!s.force && s.view.covers(c,goal))) {
            if (settle) {
                trace::Scope hit({"map","render","map_sheet_hit"},c.parent);
                c.cancel=false;
                s.dirty=false;
            }
        } else if (!c.done) {
            c.cancel=true;
            s.dirty=true;
        } else {
            auto op=trace::begin({"map","cache",early?(zooming?"map_early_zoom":"map_early_pan"):"map_settle"},c.parent);
            c.ahead_x=c.ahead_y=0;
            if (!moving && s.follow && (s.forward_x || s.forward_y)) {
                trace::Scope ahead({"map","gps","map_course_plan"},op.id);
                c.ahead_x=s.forward_x;
                c.ahead_y=s.forward_y;
            } else if (!zooming && c.count && (dx || dy) && (moving || !s.follow)) {
                if (std::abs(dx)>=std::abs(dy)) c.ahead_x=dx>0?1:-1;
                else c.ahead_y=dy>0?1:-1;
            }
            c.bypass=s.force && s.selected==c.style;
            if (s.selected!=c.style) {
                s.view.switch_layer(c,s.selected);
                s.force=true;
            } else s.view.prepare(c,goal);
            trace::finish(op,start(c,goal,s.force));
            s.planned=lv_tick_get();
            s.dirty=s.force=false;
            s.nav.redraw=true;
        }
    }
    const int before=s.view.shown;
    s.view.update(s.cache);
    if (!s.nav.active && !s.dirty) s.view.pack(s.cache);
    if (s.nav.redraw || before!=s.view.shown) {
        s.view.preview(s.cache,s.nav.active?s.nav.preview:s.target);
        s.nav.redraw=false;
    }
}
void retry(lv_event_t *)
{
    auto &s=*session();
    if (s.restart || s.paused || s.nav.active) return;
    trace::Scope t({"map","ui","map_retry"},s.cache.parent);
    s.force=true;
    refresh(s);
}
void locate(lv_event_t *)
{
    auto &s=*session();
    if (s.restart || s.paused || s.nav.active) return;
    trace::Scope t({"map","gps","map_follow"},s.cache.parent);
    s.follow=true;
    s.fix_state=-1;
    follow(s);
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
    if (!s->paused && !s->restart) {
        gesture::observer=nullptr;
        s->nav.cancel();
    }
    s->paused=true;
    s->restart=false;
    s->cache.touching=false;
    s->cache.shutdown=true;
    s->cache.cancel=true;
    stop_gps(*s);
    if (s->view.page) lv_obj_add_flag(s->view.page,LV_OBJ_FLAG_HIDDEN);
    if (s->cache.done && !s->cache.service) discard(*s);
    return ESP_OK;
}
esp_err_t restore(app::Id,void *)
{
    auto &s=*session();
    if (!s.cache.done || s.cache.service) {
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
    return session() && (!session()->cache.done || session()->cache.service) ? ESP_ERR_INVALID_STATE : ESP_OK;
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
}
