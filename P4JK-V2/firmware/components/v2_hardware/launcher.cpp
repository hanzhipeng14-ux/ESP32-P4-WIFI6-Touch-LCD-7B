#ifndef P4_SIM
#include "v2_fonts.hpp"
#endif
#include "launcher.hpp"
#include "src/draw/lv_draw_triangle.h"
#include "v2_settings.hpp"
#include "wifi_page.hpp"
#include "v2_statusbar.hpp"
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
LV_FONT_DECLARE(settings_title)
#ifdef P4_SIM
extern uint8_t backdrop[1024*600*3];
#else
extern const uint8_t backdrop[] asm("_binary_gemini_bgr_start");
#endif
}

namespace v2::launcher {
const lv_font_t *font(Face face)
{
#ifndef P4_SIM
    switch (face) {
    case Face::Date: return fonts::face(fonts::Role::Date,&home_date);
    case Face::Clock: return fonts::face(fonts::Role::Clock,&home_clock);
    case Face::Status: return fonts::face(fonts::Role::Status,&home_small);
    default: return fonts::face(fonts::Role::Menu,&home_ui);
    }
#else
    switch (face) {
    case Face::Date: return &home_date;
    case Face::Clock: return &home_clock;
    case Face::Status: return &home_small;
    default: return &home_ui;
    }
#endif
}

namespace {
struct Screen {
    lv_obj_t *root, *clock, *date;
    lv_obj_t *error;
    lv_obj_t *hands[3];
    lv_point_precise_t points[3][2];
    int seconds = -1;
    Desktop hooks;
};
Screen ui{};
lv_image_dsc_t image{};
std::atomic<unsigned> current{1};
enum Action { Settings, Monitor, Wifi, Map, Back };
const char *const names[] = {"home_settings","home_monitor","home_wifi","home_map","home_back"};

void hide(lv_obj_t *obj, bool hidden)
{
    if (hidden) lv_obj_add_flag(obj,LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(obj,LV_OBJ_FLAG_HIDDEN);
}

void enter(Action action)
{
    trace::Scope op({action==Map?"map":"system","desktop",names[action]});
    hide(ui.error,true);
    switch (action) {
    case Settings:
        if (!settings::open(ui.root,[](settings::Route dest) {
                enter(dest==settings::Route::Wifi ? Wifi :
                      dest==settings::Route::Monitor ? Monitor : Back);
            })) {
            op.result=ESP_ERR_NO_MEM;
            break;
        }
        current.store(5);
        break;
    case Monitor:
        settings::close();
        hide(ui.root,true);
        current.store(1);
        break;
    case Wifi:
        open_wifi(nullptr);
        if (!wifi_visible()) op.result = ESP_FAIL;
        break;
    case Map:
        op.result=ui.hooks.map?ui.hooks.map(op.id()):ESP_ERR_INVALID_STATE;
        break;
    case Back:
        back();
        break;
    }
    if (op.result != ESP_OK) hide(ui.error,false);
}

void click(lv_event_t *event)
{
    enter(Action(uintptr_t(lv_event_get_user_data(event))));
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

// Cover the old raster tile completely, including its pressed state.
void draw_map(lv_event_t *event)
{
    auto *layer=lv_event_get_layer(event);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(event),&a);
    auto triangle=[&](int x,int y,int u,int v,int w,int h,uint32_t color) {
        lv_draw_triangle_dsc_t d;
        lv_draw_triangle_dsc_init(&d);
        d.p[0].x=a.x1+x; d.p[0].y=a.y1+y;
        d.p[1].x=a.x1+u; d.p[1].y=a.y1+v;
        d.p[2].x=a.x1+w; d.p[2].y=a.y1+h;
        d.color=lv_color_hex(color);
        lv_draw_triangle(layer,&d);
    };
    auto fold=[&](int x,int y,int dy,uint32_t color) {
        triangle(x,y,x+32,y+dy,x+32,y+dy+60,color);
        triangle(x,y,x+32,y+dy+60,x,y+60,color);
    };
    fold(55,67,-12,0x53dbb0);
    fold(87,55,12,0x27a5d6);
    fold(119,67,-12,0x82dfa1);
    triangle(55,93,87,77,87,87,0xf1ffce);
    triangle(55,93,87,87,55,102,0xf1ffce);
    triangle(119,92,151,76,151,85,0xffedb5);
    triangle(119,92,151,85,119,101,0xffedb5);
    triangle(84,70,122,70,103,101,0xff5360);
    auto circle=[&](int r,uint32_t color) {
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.bg_color=lv_color_hex(color);
        d.radius=LV_RADIUS_CIRCLE;
        lv_area_t area{a.x1+103-r,a.y1+60-r,a.x1+103+r,a.y1+60+r};
        lv_draw_rect(layer,&d,&area);
    };
    circle(22,0xff5360);
    circle(10,0xfffaf1);
}

bool button(lv_obj_t *parent,int x,int y,int w,int h,Action action,const char *text=nullptr)
{
    auto *obj = box(parent,x,y,w,h,text ? 0x183253 : 0x9ceaff,text ? 14 : 26);
    if (!obj) return false;
    if (action==Map) {
        lv_obj_set_style_bg_color(obj,lv_color_hex(0x202e4b),0);
        lv_obj_set_style_bg_grad_color(obj,lv_color_hex(0x091431),0);
        lv_obj_set_style_bg_grad_dir(obj,LV_GRAD_DIR_VER,0);
        lv_obj_set_style_border_width(obj,1,0);
        lv_obj_set_style_border_color(obj,lv_color_hex(0x40516c),0);
        lv_obj_set_style_bg_color(obj,lv_color_hex(0x28517a),LV_STATE_PRESSED);
        if (!lv_obj_add_event_cb(obj,draw_map,LV_EVENT_DRAW_MAIN,nullptr)) return false;
        auto *caption=label(obj,0,0,"地图");
        if (!caption) return false;
#ifdef P4_SIM
        lv_obj_set_style_text_font(caption,&settings_title,0);
#else
        lv_obj_set_style_text_font(caption,fonts::face(fonts::Role::Menu,&settings_title),0);
#endif
        lv_obj_align(caption,LV_ALIGN_CENTER,0,56);
    } else if (!text) lv_obj_set_style_bg_opa(obj,0,0);
#ifndef P4_SIM
    if (!text && unsigned(action)<3) {
        static const char *const captions[]={"设置","系统监控","无线网络"};
        auto *strip=box(obj,27,140,152,38,0x091431,6);
        if (!strip) return false;
        auto *caption=label(strip,0,0,captions[unsigned(action)]);
        if (!caption) return false;
        lv_obj_remove_flag(caption,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_center(caption);
    }
#endif
    if (action!=Map) lv_obj_set_style_bg_opa(obj,LV_OPA_30,LV_STATE_PRESSED);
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

void navigate(bool wireless)
{
    if (!ui.root || (wireless && wifi_visible())) return;
    if (ui.hooks.home(0)!=ESP_OK) return;
    enter(wireless ? Wifi : Monitor);
}

unsigned layout() { return current.load(); }
void reset()
{
    settings::close();
    ui = {};
    current.store(1);
#ifndef P4_SIM
    fonts::reset();
#endif
}

void back()
{
    if (!ui.root) return;
    settings::close();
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
    // The original artwork includes a baked-in header. Never expose it in full screen.
    if (!box(root,0,0,1024,statusbar::height,0x050a19,0)) return false;
    if (!dial(root)) return false;
    ui.clock = label(root,30,386,"--:--:--",Face::Clock);
    ui.date = label(root,30,470,"时间未同步",Face::Date,0xd8e7ff);
    if (!ui.clock || !ui.date) return false;
    for (auto *text : {ui.clock,ui.date}) {
        lv_obj_set_width(text,460);
        lv_obj_set_style_text_align(text,LV_TEXT_ALIGN_CENTER,0);
    }
    for (int i=0;i<4;++i)
        if (!button(root,530+234*(i%2),92+230*(i/2),206,206,Action(i))) return false;
    ui.error = label(root,155,522,"无法打开 请重试",Face::Text,0xffaa88);
    if (!ui.error) return false;
    back();
    return true;
}

void draw(const std::tm &local)
{
    if (current.load()==5) settings::poll();
    if (!ui.root || current.load()!=4 || (ui.hooks.foreground && ui.hooks.foreground())) return;
    char buf[64];
    move_hands((local.tm_hour%12)*3600+local.tm_min*60+local.tm_sec);
    std::snprintf(buf,sizeof(buf),"%02d:%02d:%02d",local.tm_hour,local.tm_min,local.tm_sec);
    set(ui.clock,buf);
    if (local.tm_year>=124) {
        const char *const days[] = {"日","一","二","三","四","五","六"};
        std::snprintf(buf,sizeof(buf),"%d月%d日 星期%s",local.tm_mon+1,local.tm_mday,days[local.tm_wday]);
        set(ui.date,buf);
    } else {
        set(ui.date,"时间未同步");
    }
}
}
