#include "v2_statusbar.hpp"
#include "v2_storage.hpp"
#include <cstdio>
#include <cstring>

namespace v2::statusbar {
namespace {
constexpr uint32_t colors[] = {0x4fe8ff,0xffcc45,0x54edb2,0xffa659,0xc59aff};
struct Bar {
    lv_obj_t *root, *small, *value[5], *bar[5], *hz, *pulse[6];
    lv_obj_t *com, *com_text, *signal[4], *tf, *slash;
    lv_timer_t *lamp;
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

void update_lamp(lv_timer_t *)
{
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
    ui.tf=label(strip,868,13,LV_SYMBOL_SD_CARD,&lv_font_montserrat_14,0x8693aa);
    if (!ui.small || !ui.com || !ui.com_text || !ui.tf ||
        !box(strip,0,height-1,1024,1,0x172034,0)) return false;
    lv_obj_add_flag(ui.com,LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui.com_text,LV_OBJ_FLAG_HIDDEN);
    auto *slash=ui.slash=lv_line_create(strip);
    if (!slash) return false;
    static const lv_point_precise_t points[]={{867,29},{882,13}};
    lv_line_set_points(slash,points,2);
    lv_obj_set_style_line_color(slash,lv_color_hex(0x9eacc3),0);
    lv_obj_set_style_line_width(slash,2,0);
    constexpr int left[] = {10,132,254,392,530,694,814};
    constexpr const char *titles[] = {"C0","C1","RAM","DMA","PSRAM"};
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
        auto *track=box(strip,x+w-82,19,34,5,0x26344e,3);
        ui.bar[i]=box(strip,x+w-82,19,1,5,colors[i],3);
        if (!name || !ui.value[i] || !track || !ui.bar[i]) return false;
        lv_obj_set_style_text_font(name,&lv_font_montserrat_14,0);
        lv_obj_set_width(ui.value[i],39);
        lv_obj_set_style_text_align(ui.value[i],LV_TEXT_ALIGN_RIGHT,0);
        lv_obj_add_flag(ui.bar[i],LV_OBJ_FLAG_HIDDEN);
    }
    ui.signal[0]=box(strip,839,27,5,5,0xffffff,3);
    if (!ui.signal[0]) return false;
    for (int i=1;i<=3;++i) {
        const int r=4+i*4;
        auto *arc=ui.signal[i]=lv_arc_create(strip);
        if (!arc) return false;
        lv_obj_remove_style_all(arc);
        lv_obj_remove_flag(arc,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(arc,841-r,29-r);
        lv_obj_set_size(arc,2*r,2*r);
        lv_arc_set_bg_angles(arc,225,315);
        lv_obj_set_style_arc_width(arc,2,LV_PART_MAIN);
        lv_obj_set_style_arc_width(arc,0,LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(arc,true,LV_PART_MAIN);
    }
    return target(4,809,false) && target(818,42,true);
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
    if (ui.lamp) lv_timer_delete(ui.lamp);
    if (ui.root) lv_obj_delete(ui.root);
    ui={};
}
bool visible() { return ui.root && !lv_obj_has_flag(ui.root,LV_OBJ_FLAG_HIDDEN); }
void refresh() { if (visible()) ui.update(); }
void hide() { if (ui.root) lv_obj_add_flag(ui.root,LV_OBJ_FLAG_HIDDEN); }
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
        if (v) lv_obj_set_width(ui.bar[i],(34*v+999)/1000);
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
