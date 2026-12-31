#include "map_render.hpp"
#include "v2_track.hpp"
#include "v2_trace.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <cmath>

namespace v2::maps {
namespace {
constexpr unsigned capacity=3072;
void draw(lv_event_t *event)
{
    const auto &v=*static_cast<const View *>(lv_event_get_user_data(event));
    if (!v.dots || v.dot_count<2) return;
    const auto started=esp_timer_get_time();
    const auto options=track::status();
    const auto c=v.trail_center;
    const auto w=world(c.z);
    lv_area_t bounds;
    lv_obj_get_coords(v.trail,&bounds);
    auto *layer=lv_event_get_layer(event);
    constexpr uint32_t colors[][4]={{0x00ff78,0x00d96b,0x00b85c,0x008f48},
                                    {0xffdf00,0xffc600,0xe8a500,0xb98700},
                                    {0xff7aff,0xff56ea,0xdc3ac8,0xa7379e}};
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.round_start=d.round_end=1;
    // Bound drawing work even at continental zoom. Never bridge a segment cut.
    const unsigned stride=(v.dot_count+319)/320;
    // Draw every casing before the fill so caps never stamp dark dots into joins.
    auto pass=[&](bool outline) {
        int px=0,py=0;
        unsigned count=0;
        bool connected=false;
        for (unsigned i=0;i<v.dot_count;i++) {
            const auto &p=v.dots[i];
            if (p.cut) connected=false;
            if (connected && (v.dot_count-i-1)%stride && i+1<v.dot_count && !v.dots[i+1].cut) continue;
            double dx=std::remainder(p.x/536870912.0-c.x,1.0)*w;
            double dy=(p.y/536870912.0-c.y)*w;
            int x=512+int(std::round(v.cs*dx+v.sn*dy)),y=278+int(std::round(v.cs*dy-v.sn*dx));
            if (connected && std::abs(x-px)+std::abs(y-py)<3) continue;
            if (connected && !((x<0 && px<0)||(x>=1024 && px>=1024)||(y<0 && py<0)||(y>=556 && py>=556))
                && std::abs(x-px)<4096 && std::abs(y-py)<4096 && count<320) {
                d.p1.x=bounds.x1+px; d.p1.y=bounds.y1+py;
                d.p2.x=bounds.x1+x; d.p2.y=bounds.y1+y;
                const int base=int(options.width);
                d.width=base-(p.age==0?0:p.age==1?1:2);
                if (d.width<2) d.width=2;
                if (outline) d.width+=2;
                d.color=lv_color_hex(outline?0x063627:colors[options.color][p.age]);
                lv_draw_line(layer,&d);
                ++count;
            }
            px=x;py=y;connected=true;
        }
    };
    pass(true);
    pass(false);
    static uint32_t frame_us{},since{};
    frame_us+=uint32_t(esp_timer_get_time()-started);
    if (lv_tick_elaps(since)>=1000) {
        trace::point({"track","render","trk_draw"},esp_timer_get_time(),0,ESP_OK,int(frame_us));
        frame_us=0;since=lv_tick_get();
    }
}
}
bool View::create_trail()
{
    trail=lv_obj_create(page);
    if (!trail) return false;
    lv_obj_remove_style_all(trail);
    lv_obj_set_size(trail,1024,556);
    lv_obj_remove_flag(trail,lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    return lv_obj_add_event_cb(trail,draw,LV_EVENT_DRAW_MAIN,this)!=nullptr;
}
void View::refresh_trail(Camera center,bool moving)
{
    const bool show=track::status().show;
    track::viewport(show,center.x,center.y,1300.0/world(center.z),moving);
    trail_center=center;
    if (!show) {
        if (dots) { release_trail();lv_obj_invalidate(trail); }
        return;
    }
    if (trail_revision==track::generation()) return;
    if (!dots) {
        trace::Scope op({"track","render","trk_layer"});
        dots=static_cast<track::Dot *>(heap_caps_malloc(capacity*sizeof(*dots),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if (!dots) { op.result=ESP_ERR_NO_MEM;return; }
    }
    auto n=track::snapshot(dots,capacity,trail_revision);
    if (n==UINT32_MAX) return;
    if (dot_count || n) lv_obj_invalidate(trail);
    dot_count=n;
}
void View::release_trail()
{
    track::viewport(false,0,0,0,false);
    heap_caps_free(dots);
    dots=nullptr;dot_count=trail_revision=0;
}
}
