#include "launcher.hpp"
#include "wifi_page.hpp"
#include "v2_display_stats.hpp"
#include "v2_trace.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>

extern "C" {
LV_FONT_DECLARE(home_clock)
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
    case Face::Clock: return &home_clock;
    case Face::Status: return &home_small;
    default: return &home_ui;
    }
}

namespace {
struct Screen {
    lv_obj_t *root, *settings, *clock, *date, *small, *cpu[2], *bar[2], *hz, *pulse[6];
    lv_obj_t *com, *offline, *error;
    Desktop hooks;
    unsigned tick;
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
    ui.clock = label(root,58,153,"--:--",Face::Clock);
    ui.date = label(root,90,318,"时间未同步");
    ui.small = label(root,961,11,"--:--",Face::Status);
    ui.hz = label(root,647,11,"--Hz",Face::Status,0x99efff);
    ui.com = box(root,899,17,8,8,0x64748b,4);
    ui.offline = box(root,831,10,23,23,0x050a19,0);
    if (!ui.clock || !ui.date || !ui.small || !ui.hz || !ui.com || !ui.offline) return false;
    lv_obj_set_style_bg_opa(ui.offline,LV_OPA_70,0);
    for (int i=0;i<2;++i) {
        ui.cpu[i] = label(root,100+i*96,11,"",Face::Status,i ? 0x7dd3fc : 0x6ee7b7);
        ui.bar[i] = box(root,437+i*96,19,1,5,i ? 0xfbbf24 : 0x22d3ee,3);
        if (!ui.cpu[i] || !ui.bar[i]) return false;
        hide(ui.bar[i],true);
    }
    for (int i=0;i<6;++i) {
        ui.pulse[i] = box(root,613+5*i,21,3,2,0x5dd6ff,1);
        if (!ui.pulse[i]) return false;
    }
    for (int i=0;i<4;++i)
        if (!button(root,530+234*(i%2),92+230*(i/2),206,206,Action(i))) return false;
    if (!button(root,393,1,300,42,Monitor)) return false;
    auto *menu = ui.settings = box(root,518,74,472,468,0x091630,24);
    if (!menu) return false;
    lv_obj_add_flag(menu,LV_OBJ_FLAG_CLICKABLE);
    if (!label(menu,24,18,"设置") ||
        !button(menu,24,70,424,68,Wifi,"无线网络") ||
        !button(menu,24,150,424,68,Monitor,"系统信息") ||
        !label(menu,40,243,"存储管理    暂未接入",Face::Text,0x95a7bb) ||
        !label(menu,40,300,"系统更新    暂未接入",Face::Text,0x95a7bb) ||
        !button(menu,24,370,424,68,Back,"返回桌面")) return false;
    ui.error = label(root,90,375,"无法打开 请重试",Face::Text,0xffaa88);
    if (!ui.error) return false;
    back();
    return true;
}

void draw(const Sample &sample,bool connected)
{
    if (!ui.root || current.load()==1) return;
    char buf[64];
    const auto now = std::time(nullptr);
    std::tm local{};
#ifdef P4_SIM
    const bool valid = localtime_s(&local,&now)==0;
#else
    const bool valid = localtime_r(&now,&local)!=nullptr;
#endif
    if (valid && local.tm_year>=124) {
        std::strftime(buf,sizeof(buf),"%H:%M",&local);
        set(ui.clock,buf);
        set(ui.small,buf);
        const char *const days[] = {"日","一","二","三","四","五","六"};
        std::snprintf(buf,sizeof(buf),"%d月%d日 星期%s",local.tm_mon+1,local.tm_mday,days[local.tm_wday]);
        set(ui.date,buf);
    } else {
        set(ui.clock,"--:--");
        set(ui.small,"--:--");
        set(ui.date,"时间未同步");
    }
    for (int i=0;i<2;++i) {
        int value = sample.sequence ? sample.cpu[i] : -1;
        if (value<0) std::snprintf(buf,sizeof(buf),"CPU%d --",i);
        else std::snprintf(buf,sizeof(buf),"CPU%d %d%%",i,(value+5)/10);
        set(ui.cpu[i],buf);
        hide(ui.bar[i],value<=0);
        if (value>0) lv_obj_set_width(ui.bar[i],(44*value+999)/1000);
    }
    hide(ui.offline,connected);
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
        lv_obj_set_y(ui.pulse[i],22-height/2);
    }
    ++ui.tick;
}
}
