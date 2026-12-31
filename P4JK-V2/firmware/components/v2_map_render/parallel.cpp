#include "map_render.hpp"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include <atomic>
#include <cmath>
#include <new>

namespace v2::maps {
// Keep a tracking margin. Translation within it is just a layer move.
// Workers sample immutable RGB888 tiles. Only the LVGL owner touches the image.
struct View::Parallel {
    static constexpr int pad=24, width=1024+2*pad, height=556+2*pad;
    static constexpr size_t bytes=width*height*3;
    static constexpr int unit=65536;
    TaskHandle_t tasks[2]{};
    std::atomic<int> row{},busy{};
    std::atomic<bool> cancel{};
    const uint8_t *grid[6][6]{};
    int left{},top{},cosine{},sine{},angle{-1},visible{-1};
    uint8_t *back{},*front{};
    lv_image_dsc_t image{};
    lv_obj_t *layer{};

    void paint(int y)
    {
        // Inverse transform in Q16.16. One pair of additions per pixel.
        int u=(512-left)*unit-(width/2)*cosine-(y-height/2)*sine+unit/2;
        int v=(278-top)*unit-(width/2)*sine+(y-height/2)*cosine+unit/2;
        auto *out=back+y*width*3;
        for (int x=0;x<width;++x,u+=cosine,v+=sine,out+=3) {
            const unsigned a=unsigned(u)>>16,b=unsigned(v)>>16;
            const auto *tile=(a<6*side && b<6*side)?grid[b>>8][a>>8]:nullptr;
            if (tile) {
                const auto *src=tile+3*((b&255)*side+(a&255));
                out[0]=src[0]; out[1]=src[1]; out[2]=src[2];
            } else {
                out[0]=0x34; out[1]=0x1c; out[2]=0x0c;
            }
        }
    }
    static void loop(void *arg)
    {
        auto &p=*static_cast<Parallel *>(arg);
        for (;;) {
            ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
            while (!p.cancel.load()) {
                const int first=p.row.fetch_add(8);
                if (first>=height) break;
                for (int y=first;y<first+8 && y<height;++y) p.paint(y);
            }
            --p.busy;
        }
    }
    bool begin(Cache &c)
    {
        front=c.memory.take(bytes);
        back=front?c.memory.take(bytes):nullptr;
        if (!back) return false;
        for (int i=0;i<2;++i) {
            auto &task=tasks[i];
            if (xTaskCreatePinnedToCoreWithCaps(loop,"rgb_stripes",4096,this,2,&task,
                    i==0?1:tskNO_AFFINITY,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS) {
                task=nullptr;
                return false;
            }
        }
        image.header.magic=LV_IMAGE_HEADER_MAGIC;
        image.header.cf=LV_COLOR_FORMAT_RGB888;
        image.header.w=width;
        image.header.h=height;
        image.header.stride=width*3;
        image.data_size=bytes;
        return true;
    }
    bool launch(const Cache &c,int bearing,double cs,double sn)
    {
        left=top=0;
        const int n=c.count.load();
        for (int i=0;i<n;++i) {
            const auto &t=c.slots[i].tile;
            if (t.left<left) left=t.left;
            if (t.top<top) top=t.top;
        }
        for (auto &line:grid) for (auto &ptr:line) ptr=nullptr;
        for (int i=0;i<n;++i) {
            const auto &s=c.slots[i];
            const int x=s.tile.left-left,y=s.tile.top-top;
            if (!s.pixels || x%side || y%side || x>=6*side || y>=6*side) return false;
            grid[y/side][x/side]=s.pixels;
        }
        cosine=int(std::round(cs*unit));
        sine=int(std::round(sn*unit));
        angle=bearing;
        cancel=false;
        row=0;
        busy=2;
        for (auto task:tasks) xTaskNotifyGive(task);
        return true;
    }
    void hide(View &v)
    {
        if (!layer || lv_obj_has_flag(layer,LV_OBJ_FLAG_HIDDEN)) return;
        lv_obj_add_flag(layer,LV_OBJ_FLAG_HIDDEN);
        for (int i=0;i<v.shown;++i) if (v.objects[i])
            lv_obj_remove_flag(v.objects[i],LV_OBJ_FLAG_HIDDEN);
    }
};

void View::detach_frame()
{
    if (!parallel) return;
    auto &p=*parallel;
    p.cancel=true;
    // Join before cache::start can recycle a single tile.
    while (p.busy.load()) vTaskDelay(1);
    p.visible=p.angle=-1;
    p.hide(*this);
    if (p.layer) {
        lv_obj_delete(p.layer);
        p.layer=nullptr;
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        lv_image_cache_drop(&p.image);
#endif
    }
}

void View::stop_frames(Cache &c)
{
    if (!parallel) return;
    detach_frame();
    auto &p=*parallel;
    // No work remains. External deletion reclaims WithCaps stacks synchronously.
    for (auto task:p.tasks) if (task) vTaskDeleteWithCaps(task);
    c.memory.drop(p.front,Parallel::bytes);
    c.memory.drop(p.back,Parallel::bytes);
    auto *block=reinterpret_cast<uint8_t *>(parallel);
    p.~Parallel();
    parallel=nullptr;
    c.memory.drop(block,sizeof(Parallel));
}

void View::compose(Cache &c,Camera goal)
{
    if (parallel_failed) return;
    if (parallel && heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<(4*1024+256)*1024) {
        stop_frames(c);
        parallel_failed=true;
        return;
    }
    if (c.cancel || c.shutdown || c.handoff>=0 || c.step!=Step::Complete ||
        !shown || shown!=c.count || shown!=c.ready || failed || goal.z!=c.camera.z || sheet) {
        if (parallel) parallel->hide(*this);
        return;
    }
    if (!parallel) {
        auto *block=c.memory.take(sizeof(Parallel));
        if (block) parallel=new(block) Parallel{};
        if (!parallel || !parallel->begin(c)) {
            stop_frames(c);
            parallel_failed=true;
            return;
        }
    }
    auto &p=*parallel;
    const int dx=int(std::round(std::remainder(c.camera.x-goal.x,1.0)*world(goal.z)));
    const int dy=int(std::round((c.camera.y-goal.y)*world(goal.z)));
    const int x=int(std::round(cs*dx+sn*dy)),y=int(std::round(cs*dy-sn*dx));
    if (std::abs(x)>p.pad || std::abs(y)>p.pad) { p.hide(*this); return; }
    if (p.visible!=bearing) {
        p.hide(*this);
        if (p.busy.load()) {
            if (p.angle!=bearing) p.cancel=true;
            return;
        }
        if (p.angle!=bearing || p.cancel) {
            if (!p.launch(c,bearing,cs,sn)) { stop_frames(c); parallel_failed=true; }
            return;
        }
        if (!p.layer) {
            p.layer=lv_image_create(page);
            if (!p.layer) { stop_frames(c); parallel_failed=true; return; }
            lv_obj_move_to_index(p.layer,0);
        }
#if LV_CACHE_DEF_SIZE || LV_IMAGE_HEADER_CACHE_DEF_CNT
        if (p.image.data) lv_image_cache_drop(&p.image);
#endif
        auto *old=p.front;
        p.front=p.back;
        p.back=old;
        p.image.data=p.front;
        lv_image_set_src(p.layer,&p.image);
        lv_obj_invalidate(p.layer);
        p.visible=bearing;
    }
    if (lv_obj_has_flag(p.layer,LV_OBJ_FLAG_HIDDEN) || !lv_obj_has_flag(objects[0],LV_OBJ_FLAG_HIDDEN)) {
        for (int i=0;i<shown;++i) lv_obj_add_flag(objects[i],LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(p.layer,LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_pos(p.layer,x-p.pad,y-p.pad);
}
}
