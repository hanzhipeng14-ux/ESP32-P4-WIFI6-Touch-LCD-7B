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
#include <ctime>
#include "v2_gesture.hpp"
#include "navigation.hpp"
#include "motion.hpp"
#include "cruise.hpp"
#include "v2_diagnostics.hpp"
#include "v2_display_stats.hpp"
#include "v2_fonts.hpp"
#include "v2_theme.hpp"
#include "esp_system.h"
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
    ConfigRead config{};
    bool configuring{};
    View view;
    lv_timer_t *timer{};
    Navigation nav;
    Camera target=project(116.3974,39.9093,zoom);
    bool dirty{},force{},follow=true;
    uint32_t planned{},changed{},poll{},receiver_try{};
    bool merged{};
    int fix_state{-1};
    uint32_t browse{},motion_start{};
    int64_t first_sample{},slow_since{};
    Motion motion{};
    uint32_t last_draw{};
    double lead{};
    uint32_t last_pan{},turn_since{};
    unsigned easing{};
    float speed{};
    int mode{},heading{-1};
    // Displayed heading eases towards the filtered course over 200 ms.
    double shown_course{-1},course_from{};
    int course_target{-1};
    uint32_t course_tick{};
    int forward_x{},forward_y{};
    bool tracking{},moving{};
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
    heap_caps_free(s.cache.records);
    s.cache.records=nullptr;
    road::clear();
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
void configure(Session &s)
{
    if (!s.config.poll(s.cache.parent,false)) return;
    s.configuring=false;
    s.cache.rotate=!s.config.direction_error && s.config.course;
    if (s.cache.rotate && heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<14*1024*1024) {
        trace::Scope low({"map","render","map_dir_low"},s.cache.parent);
        low.result=ESP_ERR_NO_MEM;
        s.cache.rotate=false;
    }
    s.view.reserve_canvas(s.cache);
    {
        trace::Scope alloc({"map","road","road_alloc"},s.cache.parent);
        s.cache.records=static_cast<road::Row *>(heap_caps_malloc(32*sizeof(road::Row),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if (!s.cache.records) alloc.result=ESP_ERR_NO_MEM;
    }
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
    s.config={};
    s.configuring=true;
    configure(s);
    s.cache.style=s.selected;
    s.view.highlight(s.selected);
    gesture::observer=touch;
    s.nav={};
    s.slow_since=0;
    s.tracking=s.moving=false;
    s.motion={};
    s.lead=0;
    s.easing=s.last_pan=s.turn_since=0;
    s.mode=0;
    s.heading=-1;
    s.speed=0;
    s.forward_x=s.forward_y=0;
    s.merged=false;
    s.planned=0;
    s.receiver_try=lv_tick_get();
    s.poll=s.receiver_try-300;
    s.fix_state=-1;
    s.view.mode=s.follow?"等待定位":"手动浏览";
    s.dirty=true;
    s.changed=lv_tick_get();
    return t.result;
}
// Night decision now belongs to the global theme, which already applies the
// forced setting, the light sensor and the clock in that order.
void follow(Session &s)
{
    if (!s.receiver && lv_tick_elaps(s.receiver_try)>=2000) {
        s.receiver_try=lv_tick_get();
        trace::Scope gps({"map","gps","map_receiver"},s.cache.parent);
        s.receiver=sensors::detect_open(gps.id(),true);
        if (!s.receiver) gps.result=ESP_ERR_INVALID_STATE;
    }
    sensors::Snapshot sample{};
    int64_t segment{};
    auto p=sensors::navigation(sample,segment);
    bool live=s.receiver && p.known && p.state>=3 && p.state<=5;
    int mode=live?2:p.known?1:0;
    Camera fix=p.known?project(p.last.lon/1e7,p.last.lat/1e7,s.target.z):Camera{};
    int heading=-1;
    const bool valid=live && sample.state==sensors::State::Valid;
    if (valid && (sample.valid&sensors::Course) && sample.values.course_deg>=0 &&
        sample.values.course_deg<=360) heading=int(std::round(sample.values.course_deg))%360;
    const bool measured=valid && (sample.valid&sensors::Speed) &&
        std::isfinite(sample.values.speed_mps) && sample.values.speed_mps>=0;
    const float speed=measured?sample.values.speed_mps:0;
    const auto stats=events().read();
    auto &cache=s.cache;
    if (stats.sequence && stats.sequence!=cache.last_sample) {
        cache.last_sample=stats.sequence;
        road::Row r{};
        r.boot=trace::boot_id();
        r.ms=stats.uptime_us/1000;
        r.cpu[0]=stats.cpu[0]; r.cpu[1]=stats.cpu[1];
        const HeapStats *heaps[]={&stats.memory.internal,&stats.memory.internal_dma,&stats.memory.psram};
        for (int i=0;i<3;i++) {
            r.free[i]=heaps[i]->usage.free_bytes;
            r.largest[i]=heaps[i]->largest;
        }
        r.underruns=v2_dsi_short;
        r.hz10=display_hz_tenths();
        r.zoom=s.target.z;
        r.lanes=cache.active.load();
        r.flags=cache.decoding | (cache.rotate<<1) | (cache.writing<<2) |
            (cache.reading<<3) | (s.follow<<4) | (cache.predicting<<5);
        r.step=uint8_t(cache.step.load());
        r.fix=p.state;
        r.sats=valid && (sample.valid&sensors::Satellites)?sample.values.satellites:255;
        r.speed10=measured?int(std::fmin(32767.0,speed*36.0)):-1;
        r.reset=esp_reset_reason();
        cache.record(r);
    }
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
    s.mode=live && !valid?1:mode;
    if (live && valid) {
        if (segment>s.motion.stamp) s.motion.known=false;
        if (sample.sample_ms>s.motion.stamp && !s.motion.sample(fix,sample.sample_ms,p.last.lat/1e7,speed,heading,s.moving)) {
            trace::Scope rejected({"map","gps","map_jump"},s.cache.parent);
            rejected.result=ESP_ERR_INVALID_RESPONSE;
        }
        s.heading=s.motion.bearing?int(std::round(s.motion.course))%360:-1;
        s.speed=s.moving?speed:0;
    } else {
        s.speed=0;
        s.motion.vx=s.motion.vy=0;
        if (!s.motion.known && p.known) s.motion.shown=fix;
    }
    // Restart the 200 ms heading ease whenever the filtered course changes.
    if (s.heading>=0 && s.heading!=s.course_target) {
        s.course_target=s.heading;
        s.course_from=s.shown_course<0?double(s.heading):s.shown_course;
        s.course_tick=lv_tick_get();
    }
    const bool dark=theme::night();
    s.view.night(dark);
    s.view.veil_set(dark ? int(theme::dim()) : 0);
    // Altitude: prefer the barometer, fall back to GPS until the BMP390 is fitted.
    sensors::Snapshot baro{};
    const bool has_baro=sensors::read(sensors::pressure,esp_timer_get_time()/1000,baro) &&
        baro.state==sensors::State::Valid && (baro.valid&sensors::Pascals) &&
        std::isfinite(baro.values.pressure_pa) && baro.values.pressure_pa>0;
    const bool has_gps_alt=valid && (sample.valid&sensors::Altitude) &&
        std::isfinite(sample.values.altitude_m);
    const bool has_alt=has_baro || has_gps_alt;
    const float alt=has_baro?float(44330.0*(1.0-std::pow(baro.values.pressure_pa/101325.0,1.0/5.255)))
                            :has_gps_alt?sample.values.altitude_m:0.0f;
    s.view.telemetry(int(std::lround(speed*3.6)),s.heading,measured,s.heading>=0,has_alt,alt);
}

void animate(Session &s)
{
    auto &motion=s.motion;
    const int mode=s.mode,heading=s.heading;
    const bool live=mode==2 && motion.known;
    const double speed=s.speed;
    Camera fix=live?motion.advance(s.target.z,esp_timer_get_time()/1000,lv_tick_get()):motion.shown;
    fix.z=s.target.z;
    s.view.locate(s.nav.active?s.nav.preview:s.target,mode,fix,heading,s.cache.parent);
    // Ease the displayed heading over 200 ms along the shortest arc, then let
    // the view quantise it to the nearest pre-baked frame.
    if (s.course_target>=0) {
        const double p=std::fmin(1.0,lv_tick_elaps(s.course_tick)/200.0);
        s.shown_course=std::fmod(s.course_from+p*std::remainder(s.course_target-s.course_from,360.0)+360.0,360.0);
    }
    s.view.vehicle(s.shown_course<0?-1:int(std::lround(s.shown_course))%360,speed*3.6);
    if (!s.follow) {
        if (!auto_return(lv_tick_elaps(s.browse),s.moving,s.nav.active)) return;
        trace::Scope resume({"map","gps","map_auto_follow"},s.cache.parent);
        s.follow=true;
        s.fix_state=-1;
    }
    if (s.nav.active || (mode==s.fix_state && !live)) return;
    const double kmh=speed*3.6;
    if (!s.moving || heading<0) s.turn_since=0;
    if (s.cache.rotate && s.moving && heading>=0) {
        int delta=(heading-s.view.bearing+540)%360-180;
        if (std::abs(delta)<4) s.turn_since=0;
        else if (!s.turn_since) s.turn_since=lv_tick_get();
        if (std::abs(delta)>=4 && (kmh>=20 || lv_tick_elaps(s.turn_since)>=650)) {
            s.turn_since=0;
            trace::Scope turn({"map","gps","map_turn"},s.cache.parent);
            s.view.orient(heading%360);
            s.nav.redraw=true;
        }
    }
    Camera next=mode?fix:project(116.3974,39.9093,s.target.z);
    s.forward_x=s.forward_y=0;
    double desired=s.moving && heading>=0?std::fmin(110.0,36.0+speed*3.0):0;
    s.lead+=0.16*(desired-s.lead);
    if (s.lead>=0.5 && heading>=0) {
        // North-up: reserve space along the course, not always towards north.
        const double angle=(s.cache.rotate?s.view.bearing:heading)*0.017453292519943295;
        const double east=std::sin(angle),south=-std::cos(angle);
        const double lead=s.lead;
        next=move(fix,int(std::round(east*lead)),int(std::round(south*lead)),0,0,fix.z);
        if (s.moving) {
            if (std::abs(east)>=std::abs(south)) s.forward_x=east>0?1:-1;
            else s.forward_y=south>0?1:-1;
        }
    }
    const bool changed=mode!=s.fix_state;
    if (changed) {
        trace::Scope t({"map","gps","map_position"},s.cache.parent);
        if (!mode) t.result=ESP_ERR_NOT_FOUND;
        s.view.mode=live?(s.cache.rotate?"航向跟随":"GPS 跟随"):mode?"上次位置":"北京示例区";
        s.fix_state=mode;
    }
    next=cruise::follow(s.target,next,fix,s.view.cs,s.view.sn,kmh,changed,live,
                        s.moving,s.easing,s.last_pan);
    if (changed || Motion::distance(next,s.target)*world(next.z)>=.9) {
        s.last_pan=lv_tick_get();
        s.target=next;
        s.nav.redraw=true;
    }
    // Camera and marker move even when the worker is busy. Only replace a
    // moving batch when it is too distant to use, or on a new fix.
    auto &c=s.cache;
    if (s.dirty || !c.count || c.camera.z!=next.z) return;
    const double drift=Motion::distance(s.target,c.camera)*world(next.z);
    if (s.view.covers(c,s.target)) return;
    if (drift<1) return;
    if (!c.done && drift<360 && !changed) return;
    // Once a completed sheet runs out, even a small pan can expose an edge.
    if (!changed && ((!s.view.sheet && drift<(s.moving?36:8)) || lv_tick_elaps(s.planned)<450)) return;
    refresh(s);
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
    if (s.configuring) {
        configure(s);
        if (s.configuring) return;
    }
    s.nav.consume(s.target);
    if (s.cache.rotate && s.cache.done && !s.nav.active &&
        (s.cache.step==Step::Memory || s.view.failed)) {
        trace::Scope low({"map","render","map_dir_low"},s.cache.parent);
        low.result=ESP_ERR_NO_MEM;
        s.view.stop_frames(s.cache);
        s.cache.rotate=false;
        s.view.reserve_canvas(s.cache);
        s.view.orient(0);
        s.fix_state=-1;
        s.nav.redraw=true;
        refresh(s);
    }
    // The desktop timer that normally drives the font loader is paused while
    // the map is in front, so keep rasterising queued glyphs from here.
    fonts::poll();
    theme::poll(s.cache.parent);
    if (lv_tick_elaps(s.poll)>=250) { s.poll=lv_tick_get(); follow(s); }
    s.view.beam_step();
    s.view.veil_step();
    if (lv_tick_elaps(s.last_draw)>=55 || (s.follow && s.fix_state<0)) {
        s.last_draw=lv_tick_get();
        animate(s);
    }
    auto &c=s.cache;
    const bool moving=s.nav.active && (s.nav.drag || s.nav.pinch);
    const Camera goal=moving?s.nav.preview:s.target;
    const Camera from=c.count?c.camera:s.target;
    const int dx=int(std::round(std::remainder(goal.x-from.x,1.0)*world(goal.z)));
    const int dy=int(std::round((goal.y-from.y)*world(goal.z)));
    bool zooming=goal.z!=from.z;
    bool early=moving && (zooming || ((std::abs(dx)>=64 || std::abs(dy)>=64) &&
                                      lv_tick_elaps(s.planned)>=150));
    if (s.nav.pinch && zooming) {
        // Stop scheduling old tiles immediately, but let a continuous pinch
        // settle before spending bandwidth on an intermediate level.
        if (!c.done) { c.cancel=true; s.dirty=true; }
        if (uint32_t(esp_timer_get_time()/1000)-s.nav.zoom_changed<160) early=false;
    }
    bool settle=!s.nav.active && s.dirty && lv_tick_elaps(s.changed)>=120;
    // One latest goal, no queue. Preserve an overlapping download for a bounded
    // interval. Identical north-up grids can complete without any replacement.
    if ((early || settle) && !zooming && c.count && !c.cancel && !c.done && !s.force) {
        auto origin=[](double value,int half) {
            return int(std::floor((std::round(value)-half)/side));
        };
        const double w=world(goal.z);
        auto same_span=[&](double a,double b,int half) {
            return origin(a*w,half)==origin(b*w,half) && origin(a*w,1-half)==origin(b*w,1-half);
        };
        const bool identical=!c.rotate && same_span(from.x,goal.x,512) && same_span(from.y,goal.y,278);
        const bool near=std::abs(dx)<side && std::abs(dy)<side;
        if (identical || (near && lv_tick_elaps(s.planned)<(moving?650u:350u))) {
            if (!s.merged) {
                trace::Scope merged({"map","cache","map_merge"},c.parent);
                s.merged=true;
            }
            early=settle=false;
        }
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
            c.cruise=!s.nav.active && s.follow && s.mode==2;
            c.look_pixels=c.cruise && s.moving?cruise::horizon(s.speed*3.6,s.motion.scale,goal.z):0;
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
            s.view.stage(c);
            trace::finish(op,start(c,goal,s.force));
            s.merged=false;
            s.planned=lv_tick_get();
            s.dirty=s.force=false;
            s.nav.redraw=true;
        }
    }
    s.view.refresh_trail(s.nav.active?s.nav.preview:s.target,moving);
    const bool had_sheet=s.view.sheet!=nullptr;
    const int before=s.view.shown;
    s.view.update(s.cache);
    if (c.done && !s.nav.active && lv_tick_elaps(s.planned)>1500) s.view.trim(c);
    if (!s.view.sheet && (c.mosaic.published || (!s.dirty && !zooming && c.done))) {
        const auto deadline=esp_timer_get_time()+1800;
        for (int i=0;i<4;++i) {
            const int previous=s.view.packed;
            s.view.pack(c);
            if (s.view.sheet) { s.nav.redraw=true; break; }
            if (previous==s.view.packed || esp_timer_get_time()>=deadline) break;
        }
    }
    if (s.nav.redraw || before!=s.view.shown || (!had_sheet && s.view.sheet)) {
        s.view.preview(s.cache,s.nav.active?s.nav.preview:s.target);
        s.nav.redraw=false;
    }
    if (c.rotate && c.done) s.view.compose(c,goal);
    const bool cruising=s.follow && !s.nav.active && s.mode==2 && s.moving;
    s.view.pan_frame(c,goal,s.nav.active && s.nav.drag && !s.nav.pinch,cruising,s.forward_y);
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
    animate(s);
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
