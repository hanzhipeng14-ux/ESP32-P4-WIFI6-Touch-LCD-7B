#include "launcher.hpp"
#include "wifi_page.hpp"
#include "v2_display_stats.hpp"
#include "v2_trace.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <initializer_list>

extern "C" {
LV_FONT_DECLARE(home_clock)
LV_FONT_DECLARE(home_date)
LV_FONT_DECLARE(home_small)
LV_FONT_DECLARE(home_ui)
#ifdef P4_SIM
extern uint8_t backdrop[1024*600*3];
#else
extern const uint8_t backdrop[] asm("_binary_gemini_bgr_start");
#endif
}

namespace v2::launcher {
const lv_font_t *font(Face face)
{
    switch (face) {
    case Face::Date: return &home_date;
    case Face::Clock: return &home_clock;
    case Face::Status: return &home_small;
    default: return &home_ui;
    }
}

namespace {
constexpr uint32_t colors[] = {0x4fe8ff,0xffcc45,0x54edb2,0xffa659,0xc59aff};
struct Screen {
    lv_obj_t *root, *settings, *clock, *date, *small, *value[5], *bar[5], *hz, *pulse[6];
    lv_obj_t *com, *signal[4], *error;
    lv_obj_t *hands[3];
    lv_point_precise_t points[3][2];
    int seconds = -1;
    Desktop hooks;
    unsigned tick;
    int previous[5];
    bool initialized;
};
Screen ui{};
lv_image_dsc_t image{};
std::atomic<unsigned> current{1};
enum Action { Settings, Monitor, Wifi, Test, Back };
const char *const names[] = {"home_settings","home_monitor","home_wifi","home_test","home_back"};

void hide(lv_obj_t *obj, bool hidden)
{
    if (hidden) lv_obj_add_flag(obj,LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(obj,LV_OBJ_FLAG_HIDDEN);
}

void click(lv_event_t *event)
{
    const auto action = uintptr_t(lv_event_get_user_data(event));
    trace::Scope op({"system","desktop",names[action]});
    hide(ui.error,true);
    switch (action) {
    case Settings:
        hide(ui.settings,false);
        current.store(5);
        break;
    case Monitor:
        hide(ui.root,true);
        current.store(1);
        break;
    case Wifi:
        open_wifi(event);
        if (!wifi_visible()) op.result = ESP_FAIL;
        break;
    case Test:
        op.result = ui.hooks.launch(op.id());
        break;
    case Back:
        back();
        break;
    }
    if (op.result != ESP_OK) hide(ui.error,false);
}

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

lv_obj_t *label(lv_obj_t *parent,int x,int y,const char *text,Face face=Face::Text,
                uint32_t color=0xf8fafc)
{
    auto *obj = lv_label_create(parent);
    if (!obj) return nullptr;
    lv_obj_set_pos(obj,x,y);
    lv_obj_set_style_text_font(obj,font(face),0);
    lv_obj_set_style_text_color(obj,lv_color_hex(color),0);
    lv_label_set_text_static(obj,text);
    return obj;
}

// Angles run clockwise from twelve. The dial uses local coordinates.
lv_point_precise_t radial(int degrees,int length)
{
    lv_point_precise_t p{};
    p.x=150+lv_trigo_sin(degrees)*length/LV_TRIGO_SIN_MAX;
    p.y=150-lv_trigo_sin(degrees+90)*length/LV_TRIGO_SIN_MAX;
    return p;
}

void ticks(lv_event_t *event)
{
    lv_area_t bounds;
    lv_obj_get_coords(lv_event_get_target_obj(event),&bounds);
    auto *layer=lv_event_get_layer(event);
    lv_draw_line_dsc_t mark;
    lv_draw_line_dsc_init(&mark);
    mark.round_start=mark.round_end=1;
    for (int i=0;i<60;++i) {
        const bool major=i%5==0;
        mark.width=major ? 4 : 2;
        mark.color=lv_color_hex(major ? 0xcceaff : 0x506784);
        mark.p1=radial(i*6,major ? 122 : 133);
        mark.p2=radial(i*6,138);
        mark.p1.x+=bounds.x1;
        mark.p1.y+=bounds.y1;
        mark.p2.x+=bounds.x1;
        mark.p2.y+=bounds.y1;
        lv_draw_line(layer,&mark);
    }
}

bool dial(lv_obj_t *root)
{
    auto *face=box(root,110,72,300,300,0x091832,150);
    if (!face || !lv_obj_add_event_cb(face,ticks,LV_EVENT_DRAW_MAIN,nullptr)) return false;
    lv_obj_set_style_bg_opa(face,LV_OPA_70,0);
    lv_obj_set_style_border_color(face,lv_color_hex(0x30476a),0);
    lv_obj_set_style_border_width(face,1,0);
    lv_obj_set_style_pad_all(face,-1,0);
    const char *const hours[]={"12","3","6","9"};
    for (int i=0;i<4;++i) {
        auto *n=label(face,0,0,hours[i],Face::Date,0xe0edff);
        if (!n) return false;
        const auto pos=radial(i*90,105);
        lv_obj_align(n,LV_ALIGN_CENTER,pos.x-150,pos.y-150);
    }
    for (int i=0;i<3;++i) {
        auto *hand=ui.hands[i]=lv_line_create(face);
        if (!hand) return false;
        lv_obj_set_style_line_width(hand,i==0 ? 9 : i==1 ? 5 : 2,0);
        lv_obj_set_style_line_color(hand,lv_color_hex(i==2 ? 0x2de5ff : 0xf8fafc),0);
        lv_obj_set_style_line_rounded(hand,true,0);
        hide(hand,true);
    }
    return box(face,142,142,16,16,0x32dcff,8) && box(face,147,147,6,6,0x0a1631,3);
}

void move_hands(int seconds)
{
    if (ui.seconds==seconds) return;
    const int angles[]={seconds/120,seconds/10%360,seconds%60*6};
    constexpr int lengths[]={58,84,89};
    for (int i=0;i<3;++i) {
        auto *hand=ui.hands[i];
        if (seconds<0) { hide(hand,true); continue; }
        auto &points=ui.points[i];
        const auto tip=radial(angles[i],lengths[i]);
        if (ui.seconds>=0 && points[1].x==tip.x && points[1].y==tip.y) continue;
        lv_obj_invalidate(hand);
        points[0]=radial(angles[i],i==2 ? -24 : -7);
        points[1]=tip;
        lv_line_set_points(hand,points,2);
        hide(hand,false);
        lv_obj_invalidate(hand);
    }
    ui.seconds=seconds;
}

bool button(lv_obj_t *parent,int x,int y,int w,int h,Action action,const char *text=nullptr)
{
    auto *obj = box(parent,x,y,w,h,text ? 0x183253 : 0x9ceaff,text ? 14 : 26);
    if (!obj) return false;
    if (!text) lv_obj_set_style_bg_opa(obj,0,0);
    lv_obj_set_style_bg_opa(obj,LV_OPA_30,LV_STATE_PRESSED);
    lv_obj_add_flag(obj,LV_OBJ_FLAG_CLICKABLE);
    if (text) {
        auto *caption = label(obj,0,0,text);
        if (!caption) return false;
        lv_obj_center(caption);
    }
    return lv_obj_add_event_cb(obj,click,LV_EVENT_CLICKED,
                               reinterpret_cast<void *>(uintptr_t(action))) != nullptr;
}

void set(lv_obj_t *obj,const char *text)
{
    if (std::strcmp(lv_label_get_text(obj),text)) lv_label_set_text(obj,text);
}
}

unsigned layout() { return current.load(); }
void reset() { ui = {}; current.store(1); }

void back()
{
    if (!ui.root) return;
    hide(ui.settings,true);
    hide(ui.error,true);
    hide(ui.root,false);
    current.store(4);
}

bool mount(lv_obj_t *page, const Desktop &hooks)
{
    image.header.magic = LV_IMAGE_HEADER_MAGIC;
    image.header.cf = LV_COLOR_FORMAT_RGB888;
    image.header.w = 1024;
    image.header.h = 600;
    image.header.stride = 3072;
    image.data = backdrop;
    image.data_size = 1024*600*3;
    ui.hooks = hooks;
    auto *root = ui.root = lv_image_create(page);
    if (!root) return false;
    lv_image_set_src(root,&image);
    lv_obj_add_flag(root,LV_OBJ_FLAG_CLICKABLE);
    if (!dial(root)) return false;
    ui.clock = label(root,30,386,"--:--:--",Face::Clock);
    ui.date = label(root,30,470,"时间未同步",Face::Date,0xd8e7ff);
    if (!ui.clock || !ui.date) return false;
    for (auto *text : {ui.clock,ui.date}) {
        lv_obj_set_width(text,460);
        lv_obj_set_style_text_align(text,LV_TEXT_ALIGN_CENTER,0);
    }
    ui.small = label(root,961,11,"--:--",Face::Status);
    auto *strip = box(root,0,0,858,43,0x050a19,0);
    ui.com = box(root,899,17,8,8,0x64748b,4);
    if (!ui.clock || !ui.date || !ui.small || !ui.com || !strip) return false;
    constexpr int left[] = {10,132,254,392,530,694,814};
    constexpr const char *titles[] = {"C0","C1","RAM","DMA","PSRAM"};
    for (int i=0;i<6;++i) {
        const int w=left[i+1]-left[i]-8;
        const int x=left[i]+1;
        if (i==5) {
            ui.hz=label(strip,x+54,11,"--Hz",Face::Status,0x99efff);
            if (!ui.hz) return false;
            for (int j=0;j<6;++j) {
                ui.pulse[j]=box(strip,x+14+5*j,21,3,2,0x5dd6ff,1);
                if (!ui.pulse[j]) return false;
            }
            continue;
        }
        auto *name=label(strip,x+8,13,titles[i],Face::Status,colors[i]);
        ui.value[i]=label(strip,x+w-48,11,"--",Face::Status);
        auto *track=box(strip,x+w-82,19,34,5,0x26344e,3);
        ui.bar[i]=box(strip,x+w-82,19,1,5,colors[i],3);
        if (!name || !ui.value[i] || !track || !ui.bar[i]) return false;
        lv_obj_set_style_text_font(name,&lv_font_montserrat_14,0);
        lv_obj_set_width(ui.value[i],39);
        lv_obj_set_style_text_align(ui.value[i],LV_TEXT_ALIGN_RIGHT,0);
        hide(ui.bar[i],true);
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
    for (int i=0;i<4;++i)
        if (!button(root,530+234*(i%2),92+230*(i/2),206,206,Action(i))) return false;
    if (!button(root,4,0,809,43,Monitor) || !button(root,818,0,42,43,Wifi)) return false;
    auto *menu = ui.settings = box(root,518,74,472,468,0x091630,24);
    if (!menu) return false;
    lv_obj_add_flag(menu,LV_OBJ_FLAG_CLICKABLE);
    if (!label(menu,24,18,"设置") ||
        !button(menu,24,70,424,68,Wifi,"无线网络") ||
        !button(menu,24,150,424,68,Monitor,"系统信息") ||
        !label(menu,40,243,"存储管理    暂未接入",Face::Text,0x95a7bb) ||
        !label(menu,40,300,"系统更新    暂未接入",Face::Text,0x95a7bb) ||
        !button(menu,24,370,424,68,Back,"返回桌面")) return false;
    ui.error = label(root,155,522,"无法打开 请重试",Face::Text,0xffaa88);
    if (!ui.error) return false;
    back();
    return true;
}

#ifdef P4_SIM
const std::tm *test_time = nullptr;
#endif
void draw(const Sample &sample,const wifi::View &radio)
{
    if (!ui.root || current.load()==1) return;
    char buf[64];
    const auto now = std::time(nullptr);
    std::tm local{};
#ifdef P4_SIM
    const bool valid = test_time || localtime_s(&local,&now)==0;
    if (test_time) local=*test_time;
#else
    const bool valid = localtime_r(&now,&local)!=nullptr;
#endif
    if (valid && local.tm_year>=124) {
        move_hands((local.tm_hour%12)*3600+local.tm_min*60+local.tm_sec);
        std::strftime(buf,sizeof(buf),"%H:%M:%S",&local);
        set(ui.clock,buf);
        buf[5]=0;
        set(ui.small,buf);
        const char *const days[] = {"日","一","二","三","四","五","六"};
        std::snprintf(buf,sizeof(buf),"%d月%d日 星期%s",local.tm_mon+1,local.tm_mday,days[local.tm_wday]);
        set(ui.date,buf);
    } else {
        move_hands(-1);
        set(ui.clock,"--:--:--");
        set(ui.small,"--:--");
        set(ui.date,"时间未同步");
    }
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
            hide(ui.bar[i],true);
            continue;
        }
        std::snprintf(buf,sizeof(buf),"%d%%",(v+5)/10);
        set(ui.value[i],buf);
        hide(ui.bar[i],!v);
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
    lv_obj_set_style_bg_color(ui.signal[0],signal(0),0);
    for (int i=1;i<=3;++i) lv_obj_set_style_arc_color(ui.signal[i],signal(i),LV_PART_MAIN);
    lv_obj_set_style_bg_color(ui.com,lv_color_hex(sample.com_mode==2 ? 0x22d3ee :
        sample.com_mode ? 0x22c55e : 0x64748b),0);
    const int hz = last_display_hz();
    if (hz<0) set(ui.hz,"--Hz");
    else {
        std::snprintf(buf,sizeof(buf),"%dHz",hz);
        set(ui.hz,buf);
    }
    constexpr int wave[] = {4,8,14,10,6,3};
    for (unsigned i=0;i<6;++i) {
        const int height = hz>0 ? wave[(ui.tick+i)%6] : 2;
        lv_obj_set_height(ui.pulse[i],height);
        lv_obj_set_y(ui.pulse[i],21-height/2);
    }
    ++ui.tick;
}
}
