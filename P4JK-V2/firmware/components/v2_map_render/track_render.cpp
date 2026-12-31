#include "map_render.hpp"
#include "v2_track.hpp"
#include "v2_trace.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <cmath>
#include <cstring>
#include "src/misc/cache/instance/lv_image_cache.h"
#include <new>
#include <atomic>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

namespace v2::maps {
namespace {
constexpr unsigned capacity=3072;
constexpr uint32_t colors[][4]={{0x00ff78,0x00d96b,0x00b85c,0x008f48},
                               {0xffdf00,0xffc600,0xe8a500,0xb98700},
                               {0xff7aff,0xff56ea,0xdc3ac8,0xa7379e}};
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
// Immutable north-up crop. No LVGL calls from the stripe workers.
struct View::Pan {
    static constexpr int pitch=1280, max_h=832;
    static constexpr size_t bytes=pitch*max_h*3;
    track::Dot points[capacity];
    unsigned count{},revision{},color{},weight{};
    Camera camera{};
    int left{},top{},w{},h{};
    uint8_t *pixels{};
    const uint8_t *source{};
    lv_image_dsc_t image{};
    lv_obj_t *layer{};
    TaskHandle_t worker{};
    std::atomic<int> busy{};
    void *client{};
    int crop{},dim{};
    int64_t started{};
    uint32_t work_us{};
    bool reported{},ppa_failed{};
    std::atomic<bool> cancel{};
    void stroke(int x,int y,int u,int v,int width,uint32_t rgb)
    {
        const int dx=std::abs(u-x),dy=-std::abs(v-y),sx=x<u?1:-1,sy=y<v?1:-1;
        int err=dx+dy;
        const int r=width/2;
        while (!cancel) {
            for (int j=-r;j<=r;++j) {
                if (unsigned(y+j)>=unsigned(h)) continue;
                for (int i=-r;i<=r;++i) {
                    if (unsigned(x+i)>=unsigned(w) || 4*(i*i+j*j)>width*width) continue;
                    auto *dst=pixels+3*((y+j)*pitch+x+i);
                    dst[0]=uint8_t(rgb); dst[1]=uint8_t(rgb>>8); dst[2]=uint8_t(rgb>>16);
                }
            }
            if (x==u && y==v) break;
            const int twice=2*err;
            if (twice>=dy) { err+=dy; x+=sx; }
            if (twice<=dx) { err+=dx; y+=sy; }
        }
    }
    void paint_lines()
    {
        const unsigned stride=(count+319)/320;
        const auto scale=world(camera.z);
        for (int outline=1;outline>=0;--outline) {
            int px=0,py=0,lines=0;
            bool connected=false;
            for (unsigned i=0;i<count && lines<320 && !cancel;++i) {
                const auto &d=points[i];
                if (d.cut) connected=false;
                if (connected && (count-i-1)%stride && i+1<count && !points[i+1].cut) continue;
                const int x=512-left+int(std::round(std::remainder(d.x/536870912.-camera.x,1.)*scale));
                const int y=278-top+int(std::round((d.y/536870912.-camera.y)*scale));
                if (connected && std::abs(x-px)+std::abs(y-py)<3) continue;
                if (connected && !((x<0 && px<0)||(x>=w && px>=w)||(y<0 && py<0)||(y>=h && py>=h))
                    && std::abs(x-px)<4096 && std::abs(y-py)<4096) {
                    int size=int(weight)-(d.age==0?0:d.age==1?1:2);
                    stroke(px,py,x,y,(size<2?2:size)+2*outline,outline?0x063627:colors[color][d.age]);
                    ++lines;
                }
                px=x; py=y; connected=true;
            }
        }
    }
    static void work(void *arg)
    {
        auto &p=*static_cast<Pan *>(arg);
        for (;;) {
            ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
            const auto begin_us=esp_timer_get_time();
            bool copied=false;
            if (!p.cancel && p.client) {
                copied=View::copy_crop(p.client,p.source,p.crop,p.pixels,p.w,p.h,max_h)==ESP_OK;
                p.ppa_failed=!copied;
            }
            if (!copied) {
                for (int y=0;y<p.h && !p.cancel;++y)
                    memcpy(p.pixels+3*y*pitch,p.source+Mosaic::pitch*(p.crop+y),p.w*3);
            }
            if (!p.cancel && p.count>=2) p.paint_lines();
            // Black veil goes above the trail but below live truck lights.
            if (!p.cancel && p.dim) {
                uint8_t lut[256];
                const int gain=255-p.dim*255/100;
                for (int i=0;i<256;++i) lut[i]=uint8_t((i*gain+127)/255);
                for (int y=0;y<p.h && !p.cancel;++y) {
                    auto *line=p.pixels+3*y*pitch;
                    for (int i=0;i<3*p.w;++i) line[i]=lut[line[i]];
                }
            }
            p.work_us=uint32_t(esp_timer_get_time()-begin_us);
            p.busy.store(0);
        }
    }
    bool begin(Cache &c,const View &v,int direction)
    {
        w=int(v.raster.header.w);
        h=int(v.raster.header.h);
        if (w<1024 || w>pitch || h<556 || v.raster.header.stride!=Mosaic::pitch) return false;
        crop=0;
        if (h>max_h) {
            crop=-v.top-(max_h-556)/2+direction*100;
            if (crop<0) crop=0;
            if (crop>h-max_h) crop=h-max_h;
            h=max_h;
        }
        left=v.left; top=v.top+crop; camera=c.camera;
        source=v.buffer;
        client=v.software?nullptr:v.accelerator;
        dim=v.veil_level;
        count=v.dot_count; revision=v.trail_revision;
        const auto options=track::status();
        color=options.color; weight=options.width;
        if (count>capacity || color>=3) return false;
        if (count) memcpy(points,v.dots,count*sizeof(*points));
        if (!pixels) pixels=c.memory.take(bytes);
        if (!pixels) return false;
        if (!worker && xTaskCreatePinnedToCoreWithCaps(work,"rgb_pan",4096,this,1,&worker,
                1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS) {
            worker=nullptr;
            return false;
        }
        image.header.magic=LV_IMAGE_HEADER_MAGIC;
        image.header.cf=LV_COLOR_FORMAT_RGB888;
        image.header.w=w; image.header.h=h;
        image.header.stride=pitch*3;
        image.data_size=bytes;
        image.data=pixels;
        reported=false;
        ppa_failed=false;
        started=esp_timer_get_time();
        busy=1;
        xTaskNotifyGive(worker);
        return true;
    }
    void hide(View &v)
    {
        if (!layer || lv_obj_has_flag(layer,LV_OBJ_FLAG_HIDDEN)) return;
        lv_obj_add_flag(layer,LV_OBJ_FLAG_HIDDEN);
        if (v.sheet) lv_obj_remove_flag(v.sheet,LV_OBJ_FLAG_HIDDEN);
        if (v.trail) lv_obj_remove_flag(v.trail,LV_OBJ_FLAG_HIDDEN);
        if (v.veil && (v.veil_level || v.veil_goal)) lv_obj_remove_flag(v.veil,LV_OBJ_FLAG_HIDDEN);
    }
};

void View::drop_pan(Cache &c)
{
    if (!pan) return;
    auto &p=*pan;
    p.cancel=true;
    while (p.busy.load()) vTaskDelay(1);
    if (p.worker) vTaskDeleteWithCaps(p.worker);
    p.hide(*this);
    if (p.layer) {
        lv_obj_delete(p.layer);
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        lv_image_cache_drop(&p.image);
#endif
    }
    c.memory.drop(p.pixels,Pan::bytes);
    auto *block=reinterpret_cast<uint8_t *>(pan);
    p.~Pan();
    pan=nullptr;
    c.memory.drop(block,sizeof(Pan));
}

void View::report_cruise(Cache &c)
{
    if (!cruise_moves) return;
    const auto now=esp_timer_get_time();
    trace::point({"map","render","cruise_moves"},now,c.parent,ESP_OK,int(cruise_moves));
    trace::point({"map","render","cruise_base"},now,c.parent,ESP_OK,int(1000*cruise_base/cruise_moves));
    trace::point({"map","render","cruise_hit"},now,c.parent,ESP_OK,int(1000*cruise_hits/cruise_moves));
    trace::point({"map","render","cruise_ready"},now,c.parent,ESP_OK,int(cruise_wait));
    trace::point({"map","render","cruise_work"},now,c.parent,ESP_OK,int(cruise_cpu));
    cruise_tick=lv_tick_get();
    cruise_moves=cruise_base=cruise_hits=cruise_wait=cruise_cpu=0;
}

void View::pan_frame(Cache &c,Camera goal,bool dragging,bool cruise,int direction)
{
    const bool eligible=!c.rotate && !bearing && sheet && !using_zoom && c.done && !c.cancel &&
        c.step==Step::Complete && !c.shutdown && c.handoff<0 && c.camera.z==goal.z &&
        raster.data==buffer && buffer && veil_level==veil_goal &&
        (veil_level || (dots && dot_count>=2));
    const bool moved=cruise && (goal.x!=cruise_last.x || goal.y!=cruise_last.y || goal.z!=cruise_last.z);
    cruise_last=goal;
    if (cruise_moves && (!cruise || lv_tick_elaps(cruise_tick)>=5000)) report_cruise(c);
    if (moved && !c.rotate) {
        if (!cruise_moves) cruise_tick=lv_tick_get();
        ++cruise_moves;
        if (covers(c,goal)) ++cruise_base;
    }
    if (pan && (!eligible || pan->dim!=veil_level ||
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<5*1024*1024)) drop_pan(c);
    if (!eligible || (!dragging && !cruise)) {
        if (pan && lv_tick_elaps(pan_used)>=500) drop_pan(c);
        else if (pan) pan->hide(*this);
        return;
    }
    pan_used=lv_tick_get();
    if (!pan) {
        if (pan_retry && lv_tick_elaps(pan_retry)<2000) return;
        pan_retry=lv_tick_get();
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<Pan::bytes+6*1024*1024) return;
        auto *block=c.memory.take(sizeof(Pan));
        if (!block) return;
        pan=new(block) Pan{};
        if (!pan->begin(c,*this,cruise?direction:0)) { drop_pan(c); return; }
        pan_retry=0;
    }
    auto &p=*pan;
    if (p.busy.load()) return;
    if (!p.reported) {
        p.reported=true;
        if (cruise) {
            cruise_cpu+=p.work_us;
            cruise_wait+=uint32_t(esp_timer_get_time()-p.started);
        }
        if (p.ppa_failed) {
            software=true;
            trace::point({"map","render","pan_ppa_fail"},esp_timer_get_time(),c.parent,ESP_FAIL,-1);
        }
    }
    if (p.revision!=trail_revision) {
        // Retire the layer on the LVGL thread before handing its storage back
        // to CPU1. The live sheet and current trail stay visible while it works.
        p.hide(*this);
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        lv_image_cache_drop(&p.image);
#endif
        if (!p.begin(c,*this,cruise?direction:0)) drop_pan(c);
        return;
    }
    const int x=p.left+int(std::round(std::remainder(p.camera.x-goal.x,1.)*world(goal.z)));
    const int y=p.top+int(std::round((p.camera.y-goal.y)*world(goal.z)));
    if (x>0 || y>0 || x+p.w<1024 || y+p.h<556) { p.hide(*this); return; }
    if (!p.layer) {
        p.layer=lv_image_create(page);
        if (!p.layer) { drop_pan(c); return; }
        lv_image_set_src(p.layer,&p.image);
        lv_obj_move_to_index(p.layer,0);
    }
    if (!lv_obj_has_flag(sheet,LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(sheet,LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(trail,LV_OBJ_FLAG_HIDDEN);
        if (p.dim) lv_obj_add_flag(veil,LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(p.layer,LV_OBJ_FLAG_HIDDEN);
    }
    if (moved) ++cruise_hits;
    lv_obj_set_pos(p.layer,x,y);
}
}
