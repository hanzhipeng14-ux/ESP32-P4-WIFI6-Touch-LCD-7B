#include "v2_statusbar.hpp"
#include "v2_storage.hpp"
#ifndef P4_SIM
#include "Detection.hpp"
#endif
#include <cstdio>
#include <cstring>

namespace v2::statusbar {
namespace {
constexpr uint32_t colors[] = {0x4fe8ff,0xffcc45,0x54edb2,0xffa659,0xc59aff};
struct Bar {
    lv_obj_t *root, *small, *value[5], *bar[5], *hz, *pulse[6];
    lv_obj_t *com, *com_text, *signal[4], *tf, *slash;
    lv_timer_t *lamp;
    lv_obj_t *cell,*fill,*tip,*percent,*bolt,*glow;
    lv_obj_t *details{};
    uint32_t opened{},power_tick{},power_retry{};
    int level=-2,flow=-2;
    uint32_t accent{};
    uint32_t last_read{},last_write{},last_error{},phase{},tint{};
    unsigned light{};
    bool reading{},writing{},error{};
    const lv_font_t *font;
    Navigate navigate;
    Refresh update;
    unsigned tick;
    int previous[5];
    bool initialized;
    int strength=-2, mode=-1;
};
Bar ui{};

lv_obj_t *box(lv_obj_t *parent,int x,int y,int w,int h,uint32_t color,int radius)
{
    auto *obj = lv_obj_create(parent);
    if (!obj) return nullptr;
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj,lv_obj_flag_t(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_set_pos(obj,x,y);
    lv_obj_set_size(obj,w,h);
    lv_obj_set_style_bg_color(obj,lv_color_hex(color),0);
    lv_obj_set_style_bg_opa(obj,LV_OPA_COVER,0);
    lv_obj_set_style_radius(obj,radius,0);
    return obj;
}

lv_obj_t *label(lv_obj_t *parent,int x,int y,const char *text,const lv_font_t *face,
                uint32_t color=0xf8fafc)
{
    auto *obj = lv_label_create(parent);
    if (!obj) return nullptr;
    lv_obj_set_pos(obj,x,y);
    lv_obj_set_style_text_font(obj,face,0);
    lv_obj_set_style_text_color(obj,lv_color_hex(color),0);
    lv_label_set_text_static(obj,text);
    return obj;
}

void set(lv_obj_t *obj,const char *text)
{
    if (std::strcmp(lv_label_get_text(obj),text)) lv_label_set_text(obj,text);
}

void click(lv_event_t *event)
{
    ui.navigate(lv_event_get_user_data(event)!=nullptr);
}

bool target(int x,int width,bool wifi)
{
    auto *hit=box(ui.root,x,0,width,height,0x9ceaff,0);
    if (!hit) return false;
    lv_obj_set_style_bg_opa(hit,0,0);
    lv_obj_set_style_bg_opa(hit,LV_OPA_20,LV_STATE_PRESSED);
    lv_obj_add_flag(hit,LV_OBJ_FLAG_CLICKABLE);
    return lv_obj_add_event_cb(hit,click,LV_EVENT_CLICKED,wifi ? ui.root : nullptr)!=nullptr;
}

enum Light : unsigned { Offline, Idle, Read, Write, Mixed, Format, Error };
constexpr Light indicator(storage::State state,bool read,bool write,bool error)
{
    using S=storage::State;
    if (state==S::Offline || state==S::MountFailed || state==S::Ejecting) return Offline;
    if (state==S::ReadFailed || state==S::CleanupFailed || error) return Error;
    if (state==S::Formatting) return Format;
    if (read || write) return read?(write?Mixed:Read):Write;
    return state==S::Mounting?Offline:Idle;
}
using CardState=storage::State;
static_assert(indicator(CardState::Ready,false,false,false)==Idle);
static_assert(indicator(CardState::Ready,true,false,false)==Read);
static_assert(indicator(CardState::Ready,false,true,false)==Write);
static_assert(indicator(CardState::Ready,true,true,false)==Mixed);
static_assert(indicator(CardState::Formatting,true,true,false)==Format);
static_assert(indicator(CardState::Ready,true,false,true)==Error);
static_assert(indicator(CardState::Offline,true,true,false)==Offline);

void close_details()
{
    if (ui.details) lv_obj_delete(ui.details);
    ui.details=nullptr;
}

void update_power(uint32_t now)
{
    if (ui.level!=-2 && lv_tick_elaps(ui.power_tick)<150) return;
    ui.power_tick=now;
    int level=-1,flow=0;
#ifndef P4_SIM
    if (ui.level==-2 || lv_tick_elaps(ui.power_retry)>=5000) {
        ui.power_retry=now;
        if (!sensors::watch_power(true)) ui.level=-2;
    }
    const auto power=sensors::gauge();
    level=power.percent;
    if (level>=0) flow=power.milliamps<-30?-1:power.milliamps>30?1:0;
#endif
    if (ui.details && lv_tick_elaps(ui.opened)>=8000) close_details();
    if (ui.details) {
        char info[108]="INA226    --%    |    -- V    |    -- mA    |    -- W";
#ifndef P4_SIM
        if (level>=0) {
            const int mv=power.millivolts,ma=power.milliamps;
            const int mw=int((int64_t(mv)*(ma<0?-ma:ma)+500)/1000);
            const char *state=flow<0?LV_SYMBOL_CHARGE " IN":flow>0?"OUT":"IDLE";
            char health[16]="--",eta[20]="--";
            if (power.health>=0) std::snprintf(health,sizeof health,"%d.%d%%",power.health/10,power.health%10);
            if (power.minutes>=0) std::snprintf(eta,sizeof eta,"%dh%02dm",power.minutes/60,power.minutes%60);
            std::snprintf(info,sizeof info,"%s  %d%%  %d mAh   |   %d.%03d V   %+d mA   %d.%03d W   |   %s   SOH %s   %d.%d cyc",
                          state,level,power.remaining,mv/1000,mv%1000,ma,mw/1000,mw%1000,eta,health,
                          power.cycles10/10,power.cycles10%10);
        }
#endif
        set(ui.details,info);
    }
    const bool charging=flow<0;
    const uint32_t accent=level<0?0x8693aa:charging?0x28ebcf:
        level<15?((now/750)%2?0xff5367:0xb83045):level<30?0xffa839:0x44e79e;
    if (ui.accent!=accent) {
        ui.accent=accent;
        lv_obj_set_style_border_color(ui.cell,lv_color_hex(accent),0);
        lv_obj_set_style_bg_color(ui.tip,lv_color_hex(accent),0);
        lv_obj_set_style_bg_color(ui.fill,lv_color_hex(accent),0);
    }
    if (level!=ui.level || flow!=ui.flow) {
        ui.level=level; ui.flow=flow;
        char text[12]="--%";
        if (level>=0) std::snprintf(text,sizeof text,"%d%%",level);
        set(ui.percent,text);
        lv_obj_align_to(ui.percent,ui.cell,LV_ALIGN_CENTER,charging?4:0,0);
        lv_obj_set_width(ui.fill,level>0?(46*level+99)/100:0);
        if (charging) {
            lv_obj_remove_flag(ui.bolt,LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(ui.glow,LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(ui.bolt,LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ui.glow,LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (charging) lv_obj_set_x(ui.glow,833+int(now/150%14)*3);
}

void toggle_details(lv_event_t *)
{
    if (ui.details) { close_details(); return; }
    // Overlay the metrics only. No separate screen or input-blocking panel.
    ui.details=label(ui.root,0,0,"INA226",&lv_font_montserrat_14);
    if (!ui.details) return;
    lv_obj_set_size(ui.details,748,height-1);
    lv_obj_set_style_bg_color(ui.details,lv_color_hex(0x091829),0);
    lv_obj_set_style_bg_opa(ui.details,LV_OPA_COVER,0);
    lv_obj_set_style_text_align(ui.details,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_set_style_pad_top(ui.details,13,0);
    lv_obj_add_flag(ui.details,LV_OBJ_FLAG_CLICKABLE);
    if (!lv_obj_add_event_cb(ui.details,toggle_details,LV_EVENT_CLICKED,nullptr)) {
        close_details();
        return;
    }
    ui.opened=lv_tick_get();
    ui.power_tick=ui.opened-150;
    update_power(ui.opened);
}

void update_lamp(lv_timer_t *)
{
    if (visible()) update_power(lv_tick_get());
    const auto a=storage::take_activity();
    const auto now=lv_tick_get();
    const auto hold=[now](bool event,bool &lit,uint32_t &last,uint32_t duration) {
        if (event) { last=now; lit=true; }
        else if (lit && now-last>=duration) lit=false;
    };
    hold(a.read,ui.reading,ui.last_read,150);
    hold(a.write,ui.writing,ui.last_write,150);
    hold(a.error,ui.error,ui.last_error,1500);
    if (a.state==CardState::Offline || a.state==CardState::MountFailed)
        ui.reading=ui.writing=ui.error=false;
    if (!visible()) return;
    const auto light=indicator(a.state,ui.reading,ui.writing,ui.error);
    if (light!=ui.light) {
        ui.light=light;
        ui.phase=now;
        if (light==Offline) lv_obj_remove_flag(ui.slash,LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(ui.slash,LV_OBJ_FLAG_HIDDEN);
    }
    constexpr uint32_t bright[]={0x8693aa,0x26976a,0x32dcff,0xff942e,0xd08aff,0xffdc45,0xff4054};
    constexpr uint32_t dim[]={0x8693aa,0x26976a,0x176485,0x914013,0x673d96,0x936f13,0x8a1829};
    const auto tint=((now-ui.phase)/150)%2?dim[light]:bright[light];
    if (tint!=ui.tint) {
        ui.tint=tint;
        lv_obj_set_style_text_color(ui.tf,lv_color_hex(tint),0);
    }
}

bool build()
{
    auto *strip=ui.root;
    ui.small=label(strip,961,11,"--:--",ui.font);
    ui.com=box(strip,899,17,8,8,0x64748b,4);
    ui.com_text=label(strip,913,13,"COM",&lv_font_montserrat_14);
    ui.tf=label(strip,802,13,LV_SYMBOL_SD_CARD,&lv_font_montserrat_14,0x8693aa);
    if (!ui.small || !ui.com || !ui.com_text || !ui.tf ||
        !box(strip,0,height-1,1024,1,0x172034,0)) return false;
    lv_obj_add_flag(ui.com,LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui.com_text,LV_OBJ_FLAG_HIDDEN);
    auto *slash=ui.slash=lv_line_create(strip);
    if (!slash) return false;
    static const lv_point_precise_t points[]={{801,29},{816,13}};
    lv_line_set_points(slash,points,2);
    lv_obj_set_style_line_color(slash,lv_color_hex(0x9eacc3),0);
    lv_obj_set_style_line_width(slash,2,0);
    constexpr int left[] = {4,119,234,362,490,605,749};
    constexpr const char *titles[] = {"C0","C1","RAM","DMA","PS"};
    for (int i=0;i<6;++i) {
        const int w=left[i+1]-left[i]-8;
        const int x=left[i]+1;
        if (i==5) {
            ui.hz=label(strip,x+48,13,"--Hz",&lv_font_montserrat_14,0x99efff);
            if (!ui.hz) return false;
            for (int j=0;j<6;++j) {
                ui.pulse[j]=box(strip,x+14+5*j,21,3,2,0x5dd6ff,1);
                if (!ui.pulse[j]) return false;
            }
            continue;
        }
        auto *name=label(strip,x+8,13,titles[i],ui.font,colors[i]);
        ui.value[i]=label(strip,x+w-48,11,"--",ui.font);
        auto *track=box(strip,x+w-74,19,26,5,0x26344e,3);
        ui.bar[i]=box(strip,x+w-74,19,1,5,colors[i],3);
        if (!name || !ui.value[i] || !track || !ui.bar[i]) return false;
        lv_obj_set_style_text_font(name,&lv_font_montserrat_14,0);
        lv_obj_set_width(ui.value[i],39);
        lv_obj_set_style_text_align(ui.value[i],LV_TEXT_ALIGN_RIGHT,0);
        lv_obj_add_flag(ui.bar[i],LV_OBJ_FLAG_HIDDEN);
    }
    ui.signal[0]=box(strip,771,27,5,5,0xffffff,3);
    if (!ui.signal[0]) return false;
    for (int i=1;i<=3;++i) {
        const int r=4+i*4;
        auto *arc=ui.signal[i]=lv_arc_create(strip);
        if (!arc) return false;
        lv_obj_remove_style_all(arc);
        lv_obj_remove_flag(arc,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(arc,773-r,29-r);
        lv_obj_set_size(arc,2*r,2*r);
        lv_arc_set_bg_angles(arc,225,315);
        lv_obj_set_style_arc_width(arc,2,LV_PART_MAIN);
        lv_obj_set_style_arc_width(arc,0,LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(arc,true,LV_PART_MAIN);
    }
    ui.cell=box(strip,831,10,50,24,0x0e2034,5);
    ui.tip=box(strip,882,17,3,10,0x8693aa,1);
    ui.fill=box(strip,833,12,0,20,0x44e79e,3);
    ui.glow=box(strip,833,12,3,20,0x9cfff1,1);
    ui.bolt=label(strip,833,13,LV_SYMBOL_CHARGE,&lv_font_montserrat_14,0xbaffec);
    ui.percent=label(strip,0,0,"--%",&lv_font_montserrat_14);
    if (!ui.cell || !ui.tip || !ui.fill || !ui.glow || !ui.bolt || !ui.percent) return false;
    lv_obj_set_style_border_width(ui.cell,2,0);
    lv_obj_set_style_bg_opa(ui.fill,LV_OPA_50,0);
    lv_obj_set_style_bg_opa(ui.glow,LV_OPA_40,0);
    auto *hit=box(strip,821,0,73,height,0,0);
    if (!hit) return false;
    lv_obj_set_style_bg_opa(hit,LV_OPA_TRANSP,0);
    lv_obj_add_flag(hit,LV_OBJ_FLAG_CLICKABLE);
    if (!lv_obj_add_event_cb(hit,toggle_details,LV_EVENT_CLICKED,nullptr)) return false;
    return target(4,745,false) && target(750,44,true);
}
}

bool mount(lv_display_t *display,const lv_font_t *font,Navigate go,Refresh update)
{
    if (ui.root || !display || !font || !go || !update) return false;
    ui.font=font;
    ui.navigate=go;
    ui.update=update;
    // Account once at system mount, outside any application lifetime.
    lv_mem_monitor_t before{};
    lv_mem_monitor(&before);
    ui.root=box(lv_display_get_layer_top(display),0,0,1024,height,0x050a19,0);
    if (ui.root && build()) {
        ui.lamp=lv_timer_create(update_lamp,50,nullptr);
        if (!ui.lamp) { detach(); return false; }
        update_lamp(nullptr);
        refresh();
        lv_mem_monitor_t after{};
        lv_mem_monitor(&after);
        if (before.total_size && after.total_size==before.total_size && before.free_size>=after.free_size)
            std::printf("system/statusbar static=%zu B, LVGL mount delta=%zu B, largest=%zu B\n",
                        sizeof(ui),before.free_size-after.free_size,after.free_biggest_size);
        else std::printf("system/statusbar static=%zu B, LVGL mount delta unavailable\n",sizeof(ui));
        return true;
    }
    detach();
    return false;
}

void detach()
{
#ifndef P4_SIM
    sensors::watch_power(false);
#endif
    if (ui.lamp) lv_timer_delete(ui.lamp);
    if (ui.root) lv_obj_delete(ui.root);
    ui={};
}
bool visible() { return ui.root && !lv_obj_has_flag(ui.root,LV_OBJ_FLAG_HIDDEN); }
void refresh() { if (visible()) ui.update(); }
void hide() { close_details(); if (ui.root) lv_obj_add_flag(ui.root,LV_OBJ_FLAG_HIDDEN); }
void show()
{
    if (!ui.root || visible()) return;
    lv_obj_remove_flag(ui.root,LV_OBJ_FLAG_HIDDEN);
    refresh();
}

void draw(const Sample &sample,const wifi::View &radio,int hz_tenths,const std::tm *local)
{
    if (!visible()) return;
    if (!ui.lamp) update_lamp(nullptr);
    char buf[32];
    if (local) {
        std::snprintf(buf,sizeof(buf),"%02d:%02d",local->tm_hour,local->tm_min);
        set(ui.small,buf);
    } else set(ui.small,"--:--");
    const auto &mem=sample.memory;
    const auto usage=[](const HeapStats &h) { return h.usage.total ? int(h.usage.tenths) : -1; };
    const int values[]={sample.cpu[0],sample.cpu[1],usage(mem.internal),
                        usage(mem.internal_dma),usage(mem.psram)};
    for (int i=0;i<5;++i) {
        const int v=sample.sequence ? values[i] : -1;
        if (ui.initialized && ui.previous[i]==v) continue;
        ui.previous[i]=v;
        if (v<0 || v>1000) {
            set(ui.value[i],"--");
            lv_obj_add_flag(ui.bar[i],LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        std::snprintf(buf,sizeof(buf),"%d%%",(v+5)/10);
        set(ui.value[i],buf);
        if (v) lv_obj_remove_flag(ui.bar[i],LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(ui.bar[i],LV_OBJ_FLAG_HIDDEN);
        if (v) lv_obj_set_width(ui.bar[i],(26*v+999)/1000);
        const auto color=lv_color_hex(v>950 ? 0xff5661 : v>800 ? 0xff913d : colors[i]);
        lv_obj_set_style_bg_color(ui.bar[i],color,0);
        lv_obj_set_style_text_color(ui.value[i],color,0);
    }
    ui.initialized=true;
    const bool joining=radio.state && (!std::strcmp(radio.state,"Connecting...") ||
                                      !std::strcmp(radio.state,"Starting C6..."));
    const int strength=radio.ip[0] ? (radio.signal>=-60 ? 3 : radio.signal>=-75 ? 2 : 1)
                                   : joining && (ui.tick%4<2) ? 3 : -1;
    const auto signal=[strength](int i) { return lv_color_hex(i<=strength ? 0xffffff : 0x465167); };
    if (ui.strength!=strength) {
        ui.strength=strength;
        lv_obj_set_style_bg_color(ui.signal[0],signal(0),0);
        for (int i=1;i<=3;++i) lv_obj_set_style_arc_color(ui.signal[i],signal(i),LV_PART_MAIN);
    }
    if (ui.mode!=sample.com_mode) {
        ui.mode=sample.com_mode;
        if (sample.com_mode) {
            lv_obj_set_style_bg_color(ui.com,lv_color_hex(sample.com_mode==2?0x22d3ee:0x22c55e),0);
            lv_obj_remove_flag(ui.com,LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(ui.com_text,LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(ui.com,LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ui.com_text,LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (hz_tenths<0) set(ui.hz,"--Hz");
    else {
        std::snprintf(buf,sizeof(buf),"%d.%dHz",hz_tenths/10,hz_tenths%10);
        set(ui.hz,buf);
    }
    constexpr int wave[] = {4,8,14,10,6,3};
    for (unsigned i=0;i<6;++i) {
        const int height = hz_tenths>0 ? wave[(ui.tick+i)%6] : 2;
        lv_obj_set_height(ui.pulse[i],height);
        lv_obj_set_y(ui.pulse[i],21-height/2);
    }
    ++ui.tick;
}
}
