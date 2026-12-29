#include "map_render.hpp"
#include "src/draw/lv_draw_triangle.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "v2_statusbar.hpp"
#include "v2_trace.hpp"
#include <cstdio>
#include <cmath>
#include <cstring>
extern "C" { LV_FONT_DECLARE(settings_body) }
namespace v2::maps {
namespace {
constexpr int radius=26;
void draw_fix(lv_event_t *event)
{
    auto &view=*static_cast<View *>(lv_event_get_user_data(event));
    lv_area_t bounds;
    lv_obj_get_coords(view.marker,&bounds);
    int x=bounds.x1+radius,y=bounds.y1+radius;
    auto *layer=lv_event_get_layer(event);
    const auto color=lv_color_hex(view.quality==2?0x087aff:0x69778b);
    auto disk=[&](int r,lv_color_t fill,lv_opa_t opacity) {
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.radius=LV_RADIUS_CIRCLE;
        d.bg_color=fill;
        d.bg_opa=opacity;
        lv_area_t a{x-r,y-r,x+r,y+r};
        lv_draw_rect(layer,&d,&a);
    };
    disk(22,color,LV_OPA_30);
    if (view.heading>=0) {
        const float angle=view.heading*0.01745329252f;
        const float dx=std::sin(angle),dy=-std::cos(angle);
        lv_draw_triangle_dsc_t d;
        lv_draw_triangle_dsc_init(&d);
        d.color=color;
        d.p[0].x=x+25*dx; d.p[0].y=y+25*dy;
        d.p[1].x=x+7*dx-10*dy; d.p[1].y=y+7*dy+10*dx;
        d.p[2].x=x+7*dx+10*dy; d.p[2].y=y+7*dy-10*dx;
        lv_draw_triangle(layer,&d);
    }
    disk(11,lv_color_white(),LV_OPA_COVER);
    disk(8,color,LV_OPA_COVER);
}
}

void View::place(Camera center)
{
    int x=512+int(std::round(std::remainder(point.x-center.x,1.0)*world(center.z)));
    int y=278+int(std::round((point.y-center.y)*world(center.z)));
    if (!quality || x<0 || x>=1024 || y<0 || y>=556) {
        if (mx!=-100) lv_obj_add_flag(marker,LV_OBJ_FLAG_HIDDEN);
        mx=-100;
        return;
    }
    if (mx==x && my==y) return;
    lv_obj_set_pos(marker,x-radius,y-radius);
    if (mx==-100) lv_obj_remove_flag(marker,LV_OBJ_FLAG_HIDDEN);
    mx=x;
    my=y;
}
void View::locate(Camera center,int status,Camera fix,int course,uint32_t parent)
{
    if (status!=quality || course!=heading || fix.x!=point.x || fix.y!=point.y) {
        trace::Scope t({"map","render","map_marker"},parent);
        point=fix;
        if (quality!=status || heading!=course) lv_obj_invalidate(marker);
        quality=status;
        heading=course;
        place(center);
    }
}
bool View::create(lv_event_cb_t retry,lv_event_cb_t locate)
{
    page=lv_obj_create(lv_screen_active());
    if (!page) return false;
    lv_obj_remove_style_all(page);
    lv_obj_set_pos(page,0,statusbar::height);
    lv_obj_set_size(page,1024,600-statusbar::height);
    lv_obj_remove_flag(page,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(page,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(page,lv_color_hex(0x0c1c34),0);
    lv_obj_set_style_bg_opa(page,LV_OPA_COVER,0);
    lv_obj_set_style_text_font(page,&settings_body,0);
    lv_obj_set_style_text_color(page,lv_color_hex(0xf0fbff),0);
    marker=lv_obj_create(page);
    if (!marker) return false;
    lv_obj_remove_style_all(marker);
    lv_obj_remove_flag(marker,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_add_flag(marker,LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(marker,2*radius+1,2*radius+1);
    if (!lv_obj_add_event_cb(marker,draw_fix,LV_EVENT_DRAW_MAIN,this)) return false;
    info=lv_label_create(page);
    if (!info) return false;
    lv_label_set_text_static(info,"天地图   正在读取配置");
    lv_obj_set_pos(info,16,14);
    lv_obj_set_style_pad_all(info,10,0);
    lv_obj_set_style_radius(info,12,0);
    lv_obj_set_style_bg_opa(info,LV_OPA_90,0);
    lv_obj_set_style_bg_color(info,lv_color_hex(0x102643),0);
    for (int i=0;i<2;++i) {
        auto *button=lv_obj_create(page);
        if (!button) return false;
        lv_obj_remove_style_all(button);
        lv_obj_set_pos(button,888,14+i*60);
        lv_obj_set_size(button,120,48);
        lv_obj_set_style_radius(button,14,0);
        lv_obj_set_style_bg_opa(button,LV_OPA_COVER,0);
        lv_obj_set_style_bg_color(button,lv_color_hex(0x116081),0);
        lv_obj_remove_flag(button,LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(button,LV_OBJ_FLAG_CLICKABLE);
        auto *title=lv_label_create(button);
        if (!title) return false;
        lv_label_set_text_static(title,i?"回到定位":"重新加载");
        lv_obj_center(title);
        if (!lv_obj_add_event_cb(button,i?locate:retry,LV_EVENT_CLICKED,nullptr)) return false;
    }
    return true;
}
void View::update(const Cache &c)
{
    int ready=c.ready;
    while (shown<ready && !failed) {
        const auto &slot=c.slots[shown];
        trace::Scope t({"map","render","map_show"},slot.parent);
        auto &d=images[shown];
        d.header.magic=LV_IMAGE_HEADER_MAGIC;
        d.header.cf=LV_COLOR_FORMAT_RGB888;
        d.header.w=d.header.h=side;
        d.header.stride=side*3;
        d.data_size=side*side*3;
        d.data=slot.pixels;
        auto *img=lv_image_create(page);
        if (!img) { failed=true; t.result=ESP_ERR_NO_MEM; }
        else {
            objects[shown]=img;
            lv_image_set_src(img,&d);
            lv_image_set_pivot(img,0,0);
            lv_obj_set_pos(img,slot.tile.left,slot.tile.top);
            lv_obj_move_to_index(img,0);
            ++shown;
        }
    }
    const bool done=c.done;
    const auto step=c.step.load();
    const char *msg="加载中";
    switch (step) {
    case Step::Key: msg=done?"请到设置中心的地图设置检查 API Key":"正在读取配置"; break;
    case Step::Network: msg=done?"请检查无线网络":"等待无线网络"; break;
    case Step::Clock: msg=done?"时间未同步，请重试":"等待系统校时"; break;
    case Step::Loading: msg=c.count?"加载中":"获取定位"; break;
    case Step::Labels: msg="中文注记加载不完整"; break;
    case Step::Base: msg="底图加载失败"; break;
    case Step::Memory: msg="内存不足"; break;
    case Step::Complete:
        if (shown==ready && shown==c.count) {
            msg="当前瓦片无可见注记";
            for (int i=0;i<shown;++i) if (c.slots[i].changed) { msg="矢量底图和中文注记"; break; }
        }
        break;
    case Step::Cancelled: msg="已取消"; break;
    }
    if (failed) msg="显示资源不足";
    if (c.cancel) msg="正在停止上次加载";
    char text[sizeof line];
    const int count=c.count;
    const int code=done?c.result:0;
    if (code>=0x50000 && code<0x50400)
        snprintf(text,sizeof text,"天地图   %s   Z%d   %s   HTTP %d",mode,c.camera.z,msg,code-0x50000);
    else if (count)
        snprintf(text,sizeof text,"天地图   %s   Z%d   %s   %d / %d",mode,c.camera.z,msg,shown,count);
    else snprintf(text,sizeof text,"天地图   %s",msg);
    if (strcmp(text,line)) {
        strcpy(line,text);
        lv_label_set_text(info,line);
    }
}
void View::preview(const Cache &c,Camera target)
{
    place(target);
    const double scale=double(world(target.z))/world(c.camera.z);
    const int dx=int(std::round(std::remainder(c.camera.x-target.x,1.0)*world(target.z)));
    const int dy=int(std::round((c.camera.y-target.y)*world(target.z)));
    for (int i=0;i<shown;++i) {
        auto t=c.slots[i].tile;
        lv_image_set_scale(objects[i],int(scale*256));
        lv_obj_set_pos(objects[i],512+dx+int((t.left-512)*scale),278+dy+int((t.top-278)*scale));
    }
}
void View::reset()
{
    while (shown) {
        --shown;
        lv_obj_delete(objects[shown]);
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        lv_image_cache_drop(&images[shown]);
#endif
        images[shown]={};
    }
    failed=false;
}
void View::destroy()
{
    if (page) lv_obj_delete(page);
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
    for (auto &d:images) if (d.data) lv_image_cache_drop(&d);
#endif
    *this={};
}
}
