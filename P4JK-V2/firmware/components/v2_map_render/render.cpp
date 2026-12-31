#include "map_render.hpp"
#include "v2_rest.hpp"
#include "v2_storage.hpp"
#include "v2_display_stats.hpp"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "driver/ppa.h"
#include "src/draw/lv_draw_triangle.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "v2_statusbar.hpp"
#include "v2_trace.hpp"
#include "v2_fonts.hpp"
#include <cstdio>
#include <cmath>
#include <cstring>
extern "C" { LV_FONT_DECLARE(settings_body) LV_FONT_DECLARE(settings_number) LV_FONT_DECLARE(settings_sensor) }
#include "truck_images.inc"
#include "beam.inc"
namespace v2::maps {
namespace {
#include "rest_card.inc"
constexpr int radius=48;
constexpr int cone_side=128;
constexpr int cone_scale=512;   // LV_SCALE_NONE is 256, so the cone is drawn at 2x
constexpr int cab_side=96;
// Same speed tiers as the V1 cruise screen, in km/h.
uint32_t speed_tint(double kmh)
{
    if (!std::isfinite(kmh) || kmh<=0) return 0x9bacbd;
    if (kmh<40) return 0x3cdda0;
    if (kmh<80) return 0x20caff;
    if (kmh<100) return 0xffac45;
    return 0xff6068;
}
// The page has only a solid background. Keep LVGL's normal cover test but
// paint only exposed strips when an opaque, untransformed RGB sheet covers it.
void draw_background(lv_event_t *event)
{
    auto &v=*static_cast<View *>(lv_event_get_user_data(event));
    auto *image=v.sheet?v.sheet:(v.prior && v.history.data==v.buffer?v.prior:nullptr);
    if (!image || v.using_zoom || lv_image_get_rotation(image) ||
        lv_image_get_scale_x(image)!=LV_SCALE_NONE || lv_image_get_scale_y(image)!=LV_SCALE_NONE ||
        lv_obj_has_flag(image,LV_OBJ_FLAG_HIDDEN)) return;
    lv_area_t p,a;
    lv_obj_get_coords(v.page,&p);
    lv_obj_get_coords(image,&a);
    if (a.x2<p.x1 || a.x1>p.x2 || a.y2<p.y1 || a.y1>p.y2) return;
    lv_event_stop_processing(event);
    auto *layer=lv_event_get_layer(event);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color=lv_color_hex(0x0c1c34);
    d.bg_opa=LV_OPA_COVER;
    auto strip=[&](int x,int y,int right,int bottom) {
        if (right<x || bottom<y) return;
        lv_area_t area{x,y,right,bottom};
        lv_draw_rect(layer,&d,&area);
    };
    strip(p.x1,p.y1,p.x2,a.y1-1);
    strip(p.x1,a.y2+1,p.x2,p.y2);
    int y=a.y1>p.y1?a.y1:p.y1;
    int bottom=a.y2<p.y2?a.y2:p.y2;
    strip(p.x1,y,a.x1-1,bottom);
    strip(a.x2+1,y,p.x2,bottom);
}

void draw_fix(lv_event_t *event)
{
    auto &view=*static_cast<View *>(lv_event_get_user_data(event));
    lv_area_t bounds;
    lv_obj_get_coords(view.marker,&bounds);
    auto *layer=lv_event_get_layer(event);
    // Ground halo under the cab, tinted by speed tier like the V1 cruise screen.
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius=8;
    d.bg_color=lv_color_hex(view.tint);
    d.bg_opa=LV_OPA_30;
    d.border_color=lv_color_hex(view.tint);
    d.border_width=2;
    d.border_opa=LV_OPA_30;
    lv_area_t a{bounds.x1+16,bounds.y1+64,bounds.x1+79,bounds.y1+79};
    lv_draw_rect(layer,&d,&a);
}
}

void View::orient(int degrees)
{
    bearing=degrees;
    cs=std::cos(degrees*0.017453292519943295);
    sn=std::sin(degrees*0.017453292519943295);
    if (marker) lv_obj_invalidate(marker);
    refresh_vehicle();
}
void View::vehicle(int course,double speed)
{
    icon_course=course;
    kmh=speed;
    refresh_vehicle();
}
void View::refresh_vehicle()
{
    if (!cab) return;
    if (icon_course>=0) {
        // The map may rotate, so the frame is chosen from the on-screen angle.
        const int screen=((icon_course-bearing)%360+360)%360;
        const int want=int(std::lround(screen/22.5))%16;
        if (want!=frame) {
            frame=want;
            lv_image_set_src(cab,&truck[frame]);
        }
        if (beam) {
            const int angle=screen*10;
            if (lv_image_get_rotation(beam)!=angle) lv_image_set_rotation(beam,angle);
        }
    }
    const uint32_t color=speed_tint(kmh);
    if (color!=tint) {
        tint=color;
        if (marker) lv_obj_invalidate(marker);
    }
}
void View::night(bool on)
{
    const int goal=on?255:0;
    if (goal==beam_goal) return;
    beam_goal=goal;
    beam_from=beam_level;
    beam_tick=lv_tick_get();
    if (on && beam && mx!=-100 && lv_obj_has_flag(beam,LV_OBJ_FLAG_HIDDEN))
        lv_obj_remove_flag(beam,LV_OBJ_FLAG_HIDDEN);
}
void View::beam_step()
{
    if (!beam || beam_level==beam_goal) return;
    const double p=lv_tick_elaps(beam_tick)/1000.0;
    beam_level=p>=1.0?beam_goal:beam_from+int((beam_goal-beam_from)*p);
    lv_obj_set_style_image_opa(beam,lv_opa_t(beam_level),0);
    if (!beam_level && !beam_goal && !lv_obj_has_flag(beam,LV_OBJ_FLAG_HIDDEN))
        lv_obj_add_flag(beam,LV_OBJ_FLAG_HIDDEN);
}
void View::veil_set(int percent)
{
    const int goal=percent<0?0:percent>80?80:percent;
    if (goal==veil_goal) return;
    veil_goal=goal;
    veil_from=veil_level;
    veil_tick=lv_tick_get();
    if (goal && veil && lv_obj_has_flag(veil,LV_OBJ_FLAG_HIDDEN))
        lv_obj_remove_flag(veil,LV_OBJ_FLAG_HIDDEN);
}
void View::veil_step()
{
    if (!veil || veil_level==veil_goal) return;
    // Shorter than the headlight fade so a mode switch reads as one movement.
    const double p=lv_tick_elaps(veil_tick)/600.0;
    veil_level=p>=1.0?veil_goal:veil_from+int((veil_goal-veil_from)*p);
    lv_obj_set_style_bg_opa(veil,lv_opa_t(veil_level*255/100),0);
    if (!veil_level && !veil_goal && !lv_obj_has_flag(veil,LV_OBJ_FLAG_HIDDEN))
        lv_obj_add_flag(veil,LV_OBJ_FLAG_HIDDEN);
}
void View::telemetry(int kmh,int course,bool has_speed,bool has_course,bool has_alt,float alt)
{
    if (!speed || !gauge || !direction || !altitude) return;
    // Only redraw when a value actually changed.
    if (has_speed!=speed_known || (has_speed && kmh!=shown_kmh)) {
        speed_known=has_speed;
        shown_kmh=kmh;
        if (has_speed) {
            char text[16];
            std::snprintf(text,sizeof(text),"%d",kmh);
            lv_label_set_text(speed,text);
            lv_arc_set_value(gauge,kmh>0?kmh:0);
        } else {
            lv_label_set_text_static(speed,"--");
            lv_arc_set_value(gauge,0);
        }
    }
    if (has_course!=course_known || (has_course && course!=shown_course)) {
        course_known=has_course;
        shown_course=course;
        if (has_course) {
            static const char *const dir[]={"北","东北","东","东南","南","西南","西","西北"};
            char text[32];
            std::snprintf(text,sizeof(text),"%s  %03d°",dir[int((course+22.5)/45)%8],
                          int(std::lround(course))%360);
            lv_label_set_text(direction,text);
        } else {
            lv_label_set_text_static(direction,"--");
        }
    }
    const int tenths=has_alt?int(std::lround(alt*10)):-1;
    if (has_alt!=alt_known || tenths!=shown_alt) {
        alt_known=has_alt;
        shown_alt=tenths;
        if (has_alt) {
            char text[32];
            std::snprintf(text,sizeof(text),"海拔 %.1f m",double(tenths)/10.0);
            lv_label_set_text(altitude,text);
        } else {
            lv_label_set_text_static(altitude,"海拔 --");
        }
    }
}
void View::position(lv_obj_t *image,int x,int y)
{
    // Rotate the tile origin around the viewport, then pixels about the tile origin.
    const int angle=((360-bearing)%360)*10;
    if (lv_image_get_rotation(image)!=angle) lv_image_set_rotation(image,angle);
    lv_obj_set_pos(image,512+int(std::round(cs*(x-512)+sn*(y-278))),
                         278+int(std::round(cs*(y-278)-sn*(x-512))));
}
void View::place(Camera center)
{
    double dx=std::remainder(point.x-center.x,1.0)*world(center.z);
    double dy=(point.y-center.y)*world(center.z);
    int x=512+int(std::round(cs*dx+sn*dy));
    int y=278+int(std::round(cs*dy-sn*dx));
    if (!quality || x<0 || x>=1024 || y<0 || y>=556) {
        if (mx!=-100) {
            lv_obj_add_flag(marker,LV_OBJ_FLAG_HIDDEN);
            if (beam) lv_obj_add_flag(beam,LV_OBJ_FLAG_HIDDEN);
        }
        mx=-100;
        return;
    }
    if (mx==x && my==y) return;
    lv_obj_set_pos(marker,x-radius,y-radius);
    if (beam) lv_obj_set_pos(beam,x-cone_side/2,y-cone_side/2);
    if (mx==-100) lv_obj_remove_flag(marker,LV_OBJ_FLAG_HIDDEN);
    if (beam && (beam_level||beam_goal) && lv_obj_has_flag(beam,LV_OBJ_FLAG_HIDDEN))
        lv_obj_remove_flag(beam,LV_OBJ_FLAG_HIDDEN);
    mx=x;
    my=y;
}
void View::locate(Camera center,int status,Camera fix,int course,uint32_t parent)
{
    if (status!=quality || course!=heading || fix.x!=point.x || fix.y!=point.y) {
        // Coalesce interpolation frames, retain state transitions.
        if (status!=quality || lv_tick_elaps(last_marker)>=1000) {
            last_marker=lv_tick_get();
            trace::point({"map","render","map_marker"},esp_timer_get_time(),parent,ESP_OK,-1);
        }
        point=fix;
        if (quality!=status || heading!=course) lv_obj_invalidate(marker);
        quality=status;
        heading=course;
        place(center);
    }
}
void View::highlight(Style style)
{
    for (unsigned i=0;i<3;++i) {
        bool on=i==unsigned(style);
        lv_obj_set_style_bg_color(layers[i],lv_color_hex(on?0x006f95:0x102643),0);
        lv_obj_set_style_border_color(layers[i],lv_color_hex(on?0x64ecff:0x355069),0);
    }
}
void View::switch_layer(Cache &c,Style style)
{
    drop_pan(c);
    stop_frames(c);
    // Coordinator is idle. Detach all LVGL descriptors before force-dropping the old tiles.
    hide_prior(c);
    restore_sheet(c);
    reset();
    c.memory.drop(c.prior.pixels,Preview::bytes);
    c.memory.drop(c.prior.next,Preview::bytes);
    c.prior.fresh=false;
    trim(c);
    c.prior.tried=false;
    c.prior.next_save=0;
    c.style=style;
    lv_obj_remove_flag(waiting,LV_OBJ_FLAG_HIDDEN);
}
bool View::create(lv_event_cb_t retry,lv_event_cb_t locate,lv_event_cb_t select)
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
    if (!lv_obj_add_event_cb(page,draw_background,
            lv_event_code_t(LV_EVENT_DRAW_MAIN|LV_EVENT_PREPROCESS),this)) return false;
    // The whole page inherits this face, so every label follows the TF library.
    // Library has no entry in first_frame.inc, so nothing falls back to a
    // built-in glyph while the card is present.
    lv_obj_set_style_text_font(page,fonts::face(fonts::Role::Library,&settings_body),0);
    lv_obj_set_style_text_color(page,lv_color_hex(0xf0fbff),0);
    waiting=lv_label_create(page);
    if (!waiting) return false;
    lv_label_set_text_static(waiting,"正在加载地图");
    lv_obj_center(waiting);
    // Headlight cone: created before the marker so it stays below the cab, and
    // the tiles are always moved to index 0/1 so they stay below the cone.
    if (!create_trail()) return false;
    // Night veil: created after the trail and before the cone, and the tiles are
    // always moved to index 0/1, so it stays above the map and below the beam.
    veil=lv_obj_create(page);
    if (!veil) return false;
    lv_obj_remove_style_all(veil);
    lv_obj_remove_flag(veil,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_add_flag(veil,LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(veil,0,0);
    lv_obj_set_size(veil,1024,600-statusbar::height);
    lv_obj_set_style_bg_color(veil,lv_color_hex(0x000000),0);
    lv_obj_set_style_bg_opa(veil,LV_OPA_0,0);
    beam=lv_image_create(page);
    if (!beam) return false;
    lv_obj_remove_flag(beam,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_add_flag(beam,LV_OBJ_FLAG_HIDDEN);
    cone.header.magic=LV_IMAGE_HEADER_MAGIC;
    cone.header.cf=LV_COLOR_FORMAT_ARGB8888;
    cone.header.w=cone.header.h=cone_side;
    cone.header.stride=cone_side*4;
    cone.data_size=cone_side*cone_side*4;
    cone.data=beamPixels;
    lv_image_set_src(beam,&cone);
    lv_image_set_pivot(beam,cone_side/2,cone_side/2);
    lv_image_set_scale(beam,cone_scale);
    lv_image_set_antialias(beam,false);
    lv_image_set_blend_mode(beam,LV_BLEND_MODE_ADDITIVE);
    lv_obj_set_style_image_opa(beam,LV_OPA_0,0);
    lv_obj_set_pos(beam,-cone_side/2,-cone_side/2);
    marker=lv_obj_create(page);
    if (!marker) return false;
    lv_obj_remove_style_all(marker);
    lv_obj_remove_flag(marker,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_add_flag(marker,LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(marker,2*radius+1,2*radius+1);
    if (!lv_obj_add_event_cb(marker,draw_fix,LV_EVENT_DRAW_MAIN,this)) return false;
    // 16 pre-baked cab frames, 22.5 degree steps. No runtime rotation, so no
    // transform buffer and no uninitialised pixels.
    for (int i=0;i<16;++i) {
        truck[i].header.magic=LV_IMAGE_HEADER_MAGIC;
        truck[i].header.cf=LV_COLOR_FORMAT_ARGB8888;
        truck[i].header.w=truck[i].header.h=cab_side;
        truck[i].header.stride=cab_side*4;
        truck[i].data_size=cab_side*cab_side*4;
        truck[i].data=truckPixels+i*cab_side*cab_side*4;
    }
    cab=lv_image_create(marker);
    if (!cab) return false;
    lv_obj_remove_flag(cab,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_pos(cab,0,0);
    lv_image_set_antialias(cab,false);
    lv_image_set_src(cab,&truck[0]);
    frame=0;
    tint=speed_tint(0);
    info=lv_label_create(page);
    if (!info) return false;
    lv_label_set_text_static(info,"天地图   正在读取配置");
    // Right of the speed card, clear of the reload buttons on the far right.
    lv_obj_set_pos(info,166,14);
    lv_obj_set_style_pad_all(info,10,0);
    lv_obj_set_style_radius(info,12,0);
    lv_obj_set_style_bg_opa(info,LV_OPA_90,0);
    lv_obj_set_style_bg_color(info,lv_color_hex(0x102643),0);
    const char *titles[]={"矢量","卫星","地形"};
    for (int i=0;i<3;++i) {
        auto *button=layers[i]=lv_obj_create(page);
        if (!button) return false;
        lv_obj_remove_style_all(button);
        lv_obj_remove_flag(button,LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(button,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(button,668+i*116,454);
        lv_obj_set_size(button,108,54);
        lv_obj_set_style_radius(button,14,0);
        lv_obj_set_style_bg_opa(button,LV_OPA_COVER,0);
        lv_obj_set_style_border_width(button,2,0);
        auto *title=lv_label_create(button);
        if (!title) return false;
        lv_label_set_text_static(title,titles[i]);
        lv_obj_center(title);
        if (!lv_obj_add_event_cb(button,select,LV_EVENT_CLICKED,nullptr)) return false;
    }
    highlight(Style::Vector);
    activity=lv_label_create(page);
    if (!activity) return false;
    lv_obj_set_style_bg_opa(activity,LV_OPA_90,0);
    lv_obj_set_style_bg_color(activity,lv_color_hex(0x102643),0);
    lv_obj_set_style_pad_all(activity,9,0);
    lv_obj_set_style_radius(activity,12,0);
    lv_obj_align(activity,LV_ALIGN_BOTTOM_RIGHT,-16,-110);
    lv_label_set_text_static(activity,"准备地图");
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
    // V1 cruise widgets: speed gauge card plus bearing and altitude strips.
    // Screen coordinates from V1 minus the status bar height.
    auto *card=lv_obj_create(page);
    if (!card) return false;
    lv_obj_remove_style_all(card);
    lv_obj_remove_flag(card,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_pos(card,18,10);
    lv_obj_set_size(card,136,136);
    lv_obj_set_style_radius(card,68,0);
    lv_obj_set_style_bg_color(card,lv_color_hex(0x203d57),0);
    lv_obj_set_style_bg_opa(card,LV_OPA_COVER,0);
    lv_obj_set_style_bg_grad_color(card,lv_color_hex(0x040f20),0);
    lv_obj_set_style_bg_grad_dir(card,LV_GRAD_DIR_VER,0);
    lv_obj_set_style_border_width(card,2,0);
    lv_obj_set_style_border_color(card,lv_color_hex(0x527797),0);
    lv_obj_set_style_shadow_width(card,12,0);
    lv_obj_set_style_shadow_offset_y(card,5,0);
    gauge=lv_arc_create(card);
    if (!gauge) return false;
    lv_obj_remove_style_all(gauge);
    lv_obj_remove_flag(gauge,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_size(gauge,120,120);
    lv_obj_center(gauge);
    lv_arc_set_rotation(gauge,135);
    lv_arc_set_bg_angles(gauge,0,270);
    lv_arc_set_range(gauge,0,160);
    lv_arc_set_value(gauge,0);
    const lv_part_t parts[]={LV_PART_MAIN,LV_PART_INDICATOR};
    for (lv_part_t part : parts) {
        lv_obj_set_style_arc_width(gauge,6,part);
        lv_obj_set_style_arc_rounded(gauge,true,part);
    }
    lv_obj_set_style_arc_color(gauge,lv_color_hex(0x38536b),LV_PART_MAIN);
    lv_obj_set_style_arc_color(gauge,lv_color_hex(0x26ebed),LV_PART_INDICATOR);
    speed=lv_label_create(card);
    if (!speed) return false;
    lv_label_set_text_static(speed,"--");
    lv_obj_set_style_text_font(speed,fonts::face(fonts::Role::LibraryNumber,&settings_sensor),0);
    lv_obj_set_style_text_color(speed,lv_color_hex(0xf5faff),0);
    lv_obj_align(speed,LV_ALIGN_TOP_MID,0,25);
    auto *unit=lv_label_create(card);
    if (!unit) return false;
    lv_label_set_text_static(unit,"km/h");
    lv_obj_set_style_text_color(unit,lv_color_hex(0x25ceff),0);
    lv_obj_align(unit,LV_ALIGN_BOTTOM_MID,0,-22);
    const char *strips[]={"--","海拔 --"};
    lv_obj_t **labels[]={&direction,&altitude};
    for (int i=0;i<2;++i) {
        auto *strip=lv_obj_create(page);
        if (!strip) return false;
        lv_obj_remove_style_all(strip);
        lv_obj_remove_flag(strip,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
        lv_obj_set_pos(strip,18,152+i*48);
        lv_obj_set_size(strip,152,40);
        lv_obj_set_style_bg_color(strip,lv_color_hex(0x091827),0);
        lv_obj_set_style_bg_opa(strip,LV_OPA_COVER,0);
        lv_obj_set_style_radius(strip,12,0);
        auto *text=*labels[i]=lv_label_create(strip);
        if (!text) return false;
        lv_label_set_text_static(text,strips[i]);
        // The eight compass names have no built-in subset, so every one of
        // them is rasterised from the TF library.
        if (!i) lv_obj_set_style_text_font(text,fonts::face(fonts::Role::Library,&settings_body),0);
        lv_obj_set_style_text_color(text,lv_color_hex(0x45ebca),0);
        lv_obj_center(text);
    }
    rest_card=lv_obj_create(page);
    if (!rest_card) return false;
    lv_obj_remove_style_all(rest_card);
    lv_obj_remove_flag(rest_card,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    if (!lv_obj_add_event_cb(rest_card,draw_rest,LV_EVENT_DRAW_MAIN,this)) return false;
    refresh_rest(*this,true);
    map_sources(images,sizeof(images),&raster,&zoomed,&history);
    return true;
}
void View::update(Cache &c)
{
    refresh_rest(*this,false);
    int ready=c.ready;
    if (auto us=c.mosaic.elapsed.exchange(0)) map_prepare_time(MapPart::Pack,us);
    if (auto us=c.prior.build_us.exchange(0)) map_prepare_time(MapPart::Capture,us);
    if (!prior && c.prior.available && !shown) show_prior(c,c.camera);
    // Consume the completed CPU1 mosaic directly. Avoid creating then deleting
    // a full set of LVGL objects for a hot pan. Restore the tile path on failure.
    if (!sheet && !packed && !failed && !fallback && !c.rotate && !c.cancel && ready>shown &&
        ready==c.count && c.mosaic.published && c.mosaic.dst) {
        const int old=shown;
        shown=ready;
        if (prior) hide_prior(c);
        pack(c);
        if (!sheet) shown=old;
        else {
            trace::Scope present({"map","render","map_show"},c.parent);
            lv_obj_invalidate(sheet);
        }
    }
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
            lv_image_set_antialias(img,false);
            position(img,slot.tile.left,slot.tile.top);
            // A retained tile already visible in the old sheet needs no second draw.
            if (prior && buffer && history.data==buffer && shown<c.hits &&
                c.camera.z==c.prior.camera.z && slot.complete) {
                const auto w=world(c.camera.z);
                const int px=slot.tile.left-left+int(std::round(c.camera.x*w)-std::round(c.prior.camera.x*w));
                const int py=slot.tile.top-top+int(std::round(c.camera.y*w)-std::round(c.prior.camera.y*w));
                const int x=(px%w+w)%w;
                if (x>=0 && py>=0 && x+side<=int(history.header.w) && py+side<=int(history.header.h))
                    lv_obj_add_flag(img,LV_OBJ_FLAG_HIDDEN);
            }
            lv_obj_move_to_index(img,prior?1:0);
            ++shown;
        }
    }
    if ((c.done && c.count) || shown || prior) {
        if (!lv_obj_has_flag(waiting,LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(waiting,LV_OBJ_FLAG_HIDDEN);
    }
    if (shown && shown==c.count && c.prior.available) hide_prior(c);
    if (c.done && !c.prior.available && c.prior.pixels) c.memory.drop(c.prior.pixels,Preview::bytes);
    int index=c.handoff;
    if (index>=0 && (index<shown || failed) && c.handoff.compare_exchange_strong(index,-2)) {
        auto &s=c.slots[index];
        trace::Scope t({"map","render","map_label_show"},c.replacement.parent);
        auto original=s;
        s=c.replacement;
        c.replacement=original;
        if (index<shown) {
            if (c.mosaic.published && c.mosaic.copy(s) && sheet) {
                // Worker is waiting for this handoff. The LVGL owner alone touches
                // the published image, and only the changed tile needs repainting.
                if (lv_image_get_scale_x(sheet)==LV_SCALE_NONE) {
                    lv_area_t area;
                    lv_obj_get_coords(sheet,&area);
                    area.x1+=s.tile.left-left;
                    area.y1+=s.tile.top-top;
                    area.x2=area.x1+side-1;
                    area.y2=area.y1+side-1;
                    lv_obj_invalidate_area(sheet,&area);
                } else lv_obj_invalidate(sheet);
            }
            if (objects[index]) {
                auto &d=images[index];
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
                lv_image_cache_drop(&d);
#endif
                d.data=s.pixels;
                lv_image_set_src(objects[index],&d);
                lv_obj_invalidate(objects[index]);
            }
        } else t.result=ESP_ERR_NO_MEM;
        c.handoff=-1;
    }
    const bool done=c.done;
    const auto step=c.step.load();
    const char *msg="加载中";
    switch (step) {
    case Step::Key: msg=done?"请到设置中心的地图设置检查 API Key":"正在读取配置"; break;
    case Step::Network: msg=done?"请检查无线网络":"等待无线网络"; break;
    case Step::Clock: msg=done?"时间未同步，请重试":"等待系统校时"; break;
    case Step::Loading: msg=c.count && shown==c.count?"加载中文注记":"加载中"; break;
    case Step::Labels: msg="中文注记加载不完整"; break;
    case Step::Base: msg="底图加载失败"; break;
    case Step::Memory: msg="内存不足"; break;
    case Step::Complete:
        if (shown==ready && shown==c.count) {
            msg="当前瓦片无可见注记";
            for (int i=0;i<shown;++i) if (c.slots[i].changed) { msg=c.style==Style::Vector?"矢量底图和中文注记":c.style==Style::Satellite?"卫星影像和中文注记":"地形图和中文注记"; break; }
        }
        break;
    case Step::Cancelled: msg="已取消"; break;
    }
    if (prior && !done) msg="历史预览 · 加载中";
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
    if (prior && done) snprintf(text,sizeof text,"天地图   历史预览   %s",msg);
    int active=c.active.load(),opening=c.opening.load(),saved=c.saved.load();
    const bool issue=failed || (done && code && !c.cancel);
    int disk=c.disk.state.load();
    const char *state=disk==2?"写入 TF 瓦片":disk==1?"读取 TF 瓦片":issue?"加载异常":c.writing?"写入 TF 预览":c.reading?"读取 TF 预览":
        c.cancel?"切换视野":c.predicting?"方向预取":opening?"建立连接":
        active?"下载中":c.decoding?"解码中":c.waiting_labels?"等待注记":
        done?(saved>0?"空闲 · TF 预览已写入":saved<0?"空闲 · TF 预览未保存":"空闲"):step==Step::Network?"等待网络":step==Step::Clock?"等待校时":"准备地图";
    char detail[sizeof last_activity];
    if (issue && code>=0x50000 && code<0x50400)
        snprintf(detail,sizeof detail,"%s  HTTP %d",state,code-0x50000);
    else if (issue) snprintf(detail,sizeof detail,"%s  0x%X",state,unsigned(failed?ESP_ERR_NO_MEM:code));
    else if (!c.workers) snprintf(detail,sizeof detail,"%s",state);
    else snprintf(detail,sizeof detail,"%s   下载 %d/%d%s",state,active,int(c.workers),
                  active && c.decoding?"   解码中":"");
    if (done && !issue && disk!=2 && disk!=1) {
        if (disk==-1) state="TF 暂不可用";
        using storage::Owner;
        switch (storage::owner()) {
        case Owner::Server: state="TF · 文件服务独占"; break;
        case Owner::Tiles: state="TF · 地图读取"; break;
        case Owner::Fonts: state="TF · 字体加载"; break;
        case Owner::Record: state="TF · 轨迹保存"; break;
        case Owner::History: state="TF · 轨迹读取"; break;
        case Owner::Sync: state="TF · 补传读取"; break;
        case Owner::Write: state="TF · 地图写入"; break;
        case Owner::Preview: state="TF · 地图预览"; break;
        case Owner::Road: state="TF · 行车记录"; break;
        case Owner::Config: state="TF · 轨迹配置"; break;
        case Owner::Maintenance: state="TF · 存储管理"; break;
        default: if (disk==-4) state="TF · 空闲"; break;
        }
        if (disk==-2) state="TF 数据异常";
        if (disk==-3) state="缓存受限";
        unsigned pending=c.disk.used.load();
        if (pending) snprintf(detail,sizeof detail,"%s   待写 %u KiB",state,(pending+1023)/1024);
        else snprintf(detail,sizeof detail,"%s",state);
        if (c.disk.hits) {
            auto offset=strlen(detail);
            snprintf(detail+offset,sizeof detail-offset,"   TF 命中 %u",c.disk.hits.load());
        }
    }
    const int pool=c.https.load();
    if (pool>=0) {
        static constexpr const char *names[]={"空闲","下载中","建立连接","离线","等待校时","等待重连","内存受限","已释放"};
        auto offset=strlen(detail);
        snprintf(detail+offset,sizeof detail-offset,"   HTTPS %d/3 %s",pool%4,names[pool/4]);
    }
    if (strcmp(detail,last_activity)) {
        strcpy(last_activity,detail);
        lv_label_set_text(activity,last_activity);
        // A refused claim is a normal wait, not a fault: amber instead of the alarm red.
        lv_obj_set_style_text_color(activity,lv_color_hex(issue || (disk<0 && disk!=-4)?0xff9078:disk==-4?0xffc46b:done?0x6cf5ae:0x64dcff),0);
    }
    if (strcmp(text,line)) {
        strcpy(line,text);
        lv_label_set_text(info,line);
    }
}
namespace {
constexpr int stride=5*side*3;
constexpr size_t canvas_bytes=Mosaic::bytes;
static_assert(stride==Mosaic::pitch);
constexpr size_t preview_bytes=1024*556*3;

esp_err_t transfer(void *client,const uint8_t *src,int sw,int sh,int sx,int sy,int w,int h,
                   uint8_t *dst,int dw,int dh,int x,int y,float factor)
{
    ppa_srm_oper_config_t op{};
    op.in.buffer=src;
    op.in.pic_w=sw; op.in.pic_h=sh;
    op.in.block_offset_x=sx; op.in.block_offset_y=sy;
    op.in.block_w=w; op.in.block_h=h;
    op.in.srm_cm=PPA_SRM_COLOR_MODE_RGB888;
    op.out.buffer=dst;
    op.out.buffer_size=dw*dh*3;
    op.out.pic_w=dw; op.out.pic_h=dh;
    op.out.block_offset_x=x; op.out.block_offset_y=y;
    op.out.srm_cm=PPA_SRM_COLOR_MODE_RGB888;
    op.scale_x=op.scale_y=factor;
    op.mode=PPA_TRANS_MODE_BLOCKING;
    return ppa_do_scale_rotate_mirror(static_cast<ppa_client_handle_t>(client),&op);
}
}

esp_err_t View::copy_crop(void *client,const uint8_t *src,int crop,uint8_t *dst,int w,int h,int rows)
{
    return transfer(client,src,Mosaic::pitch/3,4*side,0,crop,w,h,
                    dst,Mosaic::pitch/3,rows,0,0,1.f);
}

void View::reserve_canvas(Cache &c)
{
    if (buffer || c.rotate) return;
    trace::Scope alloc({"map","render","map_canvas"},c.parent);
    // Leave space for the worst north-up grid plus scratch, besides the heap reserve.
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)>=
            canvas_bytes+20*side*side*3+5*1024*1024)
        buffer=c.memory.take(canvas_bytes);
    if (!buffer) alloc.result=ESP_ERR_NO_MEM;
}

void View::trim(Cache &c)
{
    if (!c.done || !spare) return;
    trace::Scope free({"map","render","map_back_free"},c.parent);
    if (c.mosaic.dst==spare) c.mosaic.dst=nullptr;
    c.memory.drop(spare,canvas_bytes);
}

void View::init_accelerator(Cache &c)
{
    if (!accelerator && !software) {
        trace::Scope t({"map","render","map_ppa"},c.parent);
        ppa_client_config_t cfg{};
        cfg.oper_type=PPA_OPERATION_SRM;
        cfg.data_burst_length=PPA_DATA_BURST_LENGTH_64;
        ppa_client_handle_t client{};
        t.result=ppa_register_client(&cfg,&client);
        accelerator=client;
        software=t.result!=ESP_OK;
    }
}

void View::stage(Cache &c)
{
    auto &m=c.mosaic;
    m.dst=nullptr;
    m.source=nullptr;
    m.client=nullptr;
    if (c.rotate || !c.done) return;
    if (!buffer) reserve_canvas(c);
    if (!buffer) return;
    init_accelerator(c);
    m.client=software?nullptr:accelerator;
    m.blit=[](void *client,const uint8_t *src,uint8_t *dst,int x,int y) {
        return transfer(client,src,side,side,0,0,side,side,dst,stride/3,4*side,x,y,1.f);
    };
    if (!prior || history.data!=buffer) {
        trim(c);
        m.dst=buffer;
        return;
    }
    // Keep the previous sheet read-only until the new grid has replaced it.
    const size_t room=20u*side*side*3+6u*1024*1024;
    const size_t free=heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (spare && free<room) trim(c);
    if (!spare && free>=room+canvas_bytes) {
        trace::Scope alloc({"map","render","map_back"},c.parent);
        spare=c.memory.take(canvas_bytes);
        if (!spare) alloc.result=ESP_ERR_NO_MEM;
    }
    m.dst=spare;
    m.move=[](void *client,const uint8_t *src,uint8_t *dst,Mosaic::Span r) {
        return transfer(client,src,stride/3,4*side,r.sx,r.sy,r.w,r.h,
                        dst,stride/3,4*side,r.x,r.y,1.f);
    };
    if (spare && history.data==buffer && prior_complete && !c.bypass) {
        m.source=buffer;
        m.source_w=history.header.w; m.source_h=history.header.h;
        m.source_left=left; m.source_top=top;
        m.origin=c.prior.camera;
    }
}

void View::release_canvas(Cache &c)
{
    trim(c);
    if (!buffer) return;
    if (c.mosaic.dst==buffer) c.mosaic.dst=nullptr;
    if (prior && history.data==buffer) hide_prior(c);
    trace::Scope free({"map","render","map_canvas_free"},c.parent);
    c.memory.drop(buffer,canvas_bytes);
}

// Copy one tile per budget step. Never write an attached sheet.
void View::pack(Cache &c)
{
    auto &m=c.mosaic;
    const bool staged=m.published && m.dst;
    if (c.rotate || sheet || (prior && history.data==buffer) || fallback || failed || !shown || (!staged && !c.done) || c.cancel ||
        shown!=c.count || c.ready!=shown) return;
    if (!packed) {
        if (!buffer) {
            // A complete grid already exists. Retry without reserving that grid twice.
            trace::Scope retry({"map","render","map_canvas_retry"},c.parent);
            buffer=c.memory.take(canvas_bytes);
            if (!buffer) { fallback=true; retry.result=ESP_ERR_NO_MEM; return; }
        }
        init_accelerator(c);
        left=top=0;
        for (int i=0;i<shown;++i) {
            auto &t=c.slots[i].tile;
            if (t.left<left) left=t.left;
            if (t.top<top) top=t.top;
        }
    }
    if (staged) {
        if (m.dst==spare) {
            spare=buffer;
            buffer=m.dst;
        }
        left=m.left;
        top=m.top;
        packed=shown;
    } else {
        auto &s=c.slots[packed];
        int x=s.tile.left-left,y=s.tile.top-top;
        if (x<0 || y<0 || x>4*side || y>3*side) {
            trace::Scope invalid({"map","render","map_pack"},c.parent);
            invalid.result=ESP_ERR_INVALID_SIZE;
            fallback=true;
            release_canvas(c);
            return;
        }
        {
            trace::Scope copy({"map","render","map_pack"},s.parent);
            const auto started=esp_timer_get_time();
            if (!software) {
                auto err=transfer(accelerator,s.pixels,side,side,0,0,side,side,
                                  buffer,stride/3,4*side,x,y,1.0f);
                if (err) {
                    trace::Scope failure({"map","render","map_ppa_fail"},copy.id());
                    failure.result=err;
                    software=true;
                }
            }
            if (software) for (int row=0;row<side;++row)
                memcpy(buffer+(row+y)*stride+x*3,s.pixels+row*side*3,side*3);
            map_prepare_time(MapPart::Pack,esp_timer_get_time()-started);
        }
        if (++packed!=shown) return;
    }
    trace::Scope t({"map","render","map_sheet"},c.parent);
    sheet=lv_image_create(page);
    if (!sheet) {
        fallback=true;
        t.result=ESP_ERR_NO_MEM;
        if (c.done) release_canvas(c);
        return;
    }
    raster.header.magic=LV_IMAGE_HEADER_MAGIC;
    raster.header.cf=LV_COLOR_FORMAT_RGB888;
    int width=0,height=0;
    for (int i=0;i<shown;++i) {
        const auto &t=c.slots[i].tile;
        if (t.left-left+side>width) width=t.left-left+side;
        if (t.top-top+side>height) height=t.top-top+side;
    }
    raster.header.w=staged?m.width:width;
    raster.header.h=staged?m.height:height;
    raster.header.stride=stride;
    raster.data_size=canvas_bytes;
    raster.data=buffer;
    lv_image_set_src(sheet,&raster);
    lv_image_set_pivot(sheet,0,0);
    lv_image_set_antialias(sheet,false);
    lv_obj_set_pos(sheet,left,top);
    lv_obj_move_to_index(sheet,0);
    remove_tiles();
}

bool View::covers(const Cache &c,Camera target) const
{
    if (!sheet || c.camera.z!=target.z || c.cancel ||
        (c.step!=Step::Complete && (c.done || !c.mosaic.published))) return false;
    const int x=left+int(std::round(std::remainder(c.camera.x-target.x,1.0)*world(target.z)));
    const int y=top+int(std::round((c.camera.y-target.y)*world(target.z)));
    return x<=0 && y<=0 && x+int(raster.header.w)>=1024 && y+int(raster.header.h)>=556;
}
void View::hide_prior(Cache &c)
{
    if (prior) {
        trace::Scope t({"map","render","map_prev_hide"},c.parent);
        if (history.data==buffer) {
            for (int i=0;i<shown;++i)
                if (objects[i] && lv_obj_has_flag(objects[i],LV_OBJ_FLAG_HIDDEN))
                    lv_obj_remove_flag(objects[i],LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_delete(prior);
        prior=nullptr;
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        lv_image_cache_drop(&history);
#endif
        history={};
    }
    c.prior.available=false;
}
void View::show_prior(Cache &c,Camera target)
{
    auto &p=c.prior;
    if (!p.available) return;
    if (prior && buffer && history.data==buffer) {
        const double factor=double(world(target.z))/world(p.camera.z);
        const int x=512+int(std::round(std::remainder(p.camera.x-target.x,1.0)*world(target.z)+(left-512)*factor));
        const int y=278+int(std::round((p.camera.y-target.y)*world(target.z)+(top-278)*factor));
        if (factor<0.125 || factor>8 || x>=1024 || y>=556 ||
            x+history.header.w*factor<=0 || y+history.header.h*factor<=0) {
            hide_prior(c);
            return;
        }
        if (lv_image_get_scale_x(prior)!=int(factor*256)) lv_image_set_scale(prior,int(factor*256));
        position(prior,x,y);
        return;
    }
    const double scale=double(world(target.z))/world(p.camera.z);
    int x=512+int(std::round(std::remainder(p.camera.x-target.x,1.0)*world(target.z)-512*scale));
    int y=278+int(std::round((p.camera.y-target.y)*world(target.z)-278*scale));
    if (scale<0.125 || scale>8 || x>=1024 || y>=556 || x+1024*scale<=0 || y+556*scale<=0) {
        hide_prior(c);
        if (!shown) lv_obj_remove_flag(waiting,LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (!prior) {
        trace::Scope t({"map","render","map_prev_show"},c.parent);
        prior=lv_image_create(page);
        if (!prior) { t.result=ESP_ERR_NO_MEM; p.available=false; return; }
        history.header.magic=LV_IMAGE_HEADER_MAGIC;
        history.header.cf=LV_COLOR_FORMAT_RGB888;
        history.header.w=Preview::w;
        history.header.h=Preview::h;
        history.header.stride=Preview::w*3;
        history.data_size=Preview::bytes;
        history.data=p.pixels;
        lv_image_set_src(prior,&history);
        lv_image_set_pivot(prior,0,0);
        lv_image_set_antialias(prior,false);
        lv_obj_move_to_index(prior,0);
    }
    if (lv_image_get_scale_x(prior)!=int(scale*512)) lv_image_set_scale(prior,int(scale*512));
    position(prior,x,y);
}
void View::prepare(Cache &c,Camera target)
{
    drop_pan(c);
    if (parallel && heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<9*1024*1024)
        stop_frames(c);
    restore_sheet(c);
    auto &p=c.prior;
    if (sheet && !c.rotate && !c.bypass && c.camera.z==target.z &&
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)>=5*1024*1024) {
        // Reuse the previous sheet without copying its pixels.
        hide_prior(c);
        prior_complete=c.done && c.step==Step::Complete && !c.cancel;
        for (int i=0;prior_complete && i<c.count;++i) prior_complete=c.slots[i].complete;
        history=raster;
        prior=sheet;
        sheet=nullptr;
        lv_image_set_src(prior,&history);
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        lv_image_cache_drop(&raster);
#endif
        raster={};
        p.camera=c.camera;
        p.available=true;
    } else if (p.fresh && p.next) {
        hide_prior(c);
        c.memory.drop(p.pixels,Preview::bytes);
        p.pixels=p.next;
        p.next=nullptr;
        p.camera=c.camera;
        p.available=true;
    }
    p.fresh=false;
    show_prior(c,target);
    if (!prior) lv_obj_remove_flag(waiting,LV_OBJ_FLAG_HIDDEN);
    reset();
    // An existing buffer does not need a second buffer-sized contiguous hole.
    if (buffer && heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<5*1024*1024)
        release_canvas(c);
}
void View::restore_sheet(Cache &c)
{
    if (using_zoom && sheet) lv_image_set_src(sheet,&raster);
    using_zoom=false;
    if (!scaled) return;
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
    lv_image_cache_drop(&zoomed);
#endif
    zoomed={};
    c.memory.drop(scaled,preview_bytes);
}
bool View::scale_sheet(Cache &c,int scale,int x,int y)
{
    if (!c.done || !accelerator || software || (scale!=64 && scale!=128 && scale!=512 && scale!=1024)) return false;
    int sx=0,sy=0,w=raster.header.w,h=raster.header.h;
    if (scale>=512) {
        // Crop before DMA scaling. Both 2x and 4x fit one viewport.
        const int factor=scale/256;
        sx=x<0?-x/factor:0;
        sy=y<0?-y/factor:0;
        w=1024/factor; h=556/factor;
        if (x>0 || y>0 || sx+w>int(raster.header.w) || sy+h>int(raster.header.h)) return false;
        x=y=0;
    }
    if (using_zoom && last_scale==scale && crop_x==sx && crop_y==sy) {
        lv_obj_set_pos(sheet,x,y);
        return true;
    }
    trace::Scope t({"map","render","map_scale"},c.parent);
    if (!scaled) scaled=c.memory.take(preview_bytes);
    if (!scaled) { software=true; t.result=ESP_ERR_NO_MEM; return false; }
    int dw=w*scale/256,dh=h*scale/256;
    const auto started=esp_timer_get_time();
    t.result=transfer(accelerator,buffer,stride/3,4*side,sx,sy,w,h,scaled,dw,dh,0,0,scale/256.f);
    map_prepare_time(MapPart::Ppa,esp_timer_get_time()-started);
    if (t.result) { software=true; return false; }
    last_scale=scale; crop_x=sx; crop_y=sy;
    if (!using_zoom || zoomed.header.w!=unsigned(dw) || zoomed.header.h!=unsigned(dh)) {
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        if (using_zoom) lv_image_cache_drop(&zoomed);
#endif
        zoomed=raster;
        zoomed.header.w=dw;
        zoomed.header.h=dh;
        zoomed.header.stride=dw*3;
        zoomed.data_size=dw*dh*3;
        zoomed.data=scaled;
        lv_image_set_src(sheet,&zoomed);
        lv_image_set_scale(sheet,256);
        using_zoom=true;
    }
    lv_obj_set_pos(sheet,x,y);
    lv_obj_invalidate(sheet);
    return true;
}
void View::preview(Cache &c,Camera target)
{
    place(target);
    if (prior) show_prior(c,target);
    const double scale=double(world(target.z))/world(c.camera.z);
    // Retain the last safe preview instead of overflowing LVGL transforms.
    if (scale>8 || scale<0.125) return;
    const int dx=int(std::round(std::remainder(c.camera.x-target.x,1.0)*world(target.z)));
    const int dy=int(std::round((c.camera.y-target.y)*world(target.z)));
    if (sheet) {
        int x=512+dx+int((left-512)*scale),y=278+dy+int((top-278)*scale);
        if (scale!=1 && pan) drop_pan(c);
        if (scale_sheet(c,int(scale*256),x,y)) return;
        restore_sheet(c);
        if (lv_image_get_scale_x(sheet)!=int(scale*256)) lv_image_set_scale(sheet,int(scale*256));
        lv_obj_set_pos(sheet,x,y);
        return;
    }
    for (int i=0;i<shown;++i) {
        auto t=c.slots[i].tile;
        if (lv_image_get_scale_x(objects[i])!=int(scale*256)) lv_image_set_scale(objects[i],int(scale*256));
        position(objects[i],512+dx+int((t.left-512)*scale),278+dy+int((t.top-278)*scale));
    }
}
void View::remove_tiles()
{
    for (int i=0;i<shown;++i) if (objects[i]) {
        lv_obj_delete(objects[i]);
        objects[i]=nullptr;
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        lv_image_cache_drop(&images[i]);
#endif
        images[i]={};
    }
}
void View::reset()
{
    detach_frame();
    remove_tiles();
    if (sheet) {
        lv_obj_delete(sheet);
        sheet=nullptr;
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        lv_image_cache_drop(&raster);
#endif
        raster={};
    }
    packed=shown=0;
    fallback=failed=false;
}
void View::destroy(Cache &c)
{
    report_cruise(c);
    drop_pan(c);
    stop_frames(c);
    map_sources(nullptr,0,nullptr,nullptr,nullptr);
    hide_prior(c);
    restore_sheet(c);
    reset();
    c.mosaic.client=nullptr;
    if (accelerator) {
        trace::Scope stop({"map","render","map_ppa_free"},c.parent);
        stop.result=ppa_unregister_client(static_cast<ppa_client_handle_t>(accelerator));
    }
    release_trail();
    if (page) lv_obj_delete(page);
    release_canvas(c);
    *this={};
}
}
