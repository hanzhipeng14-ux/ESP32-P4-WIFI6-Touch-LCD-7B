#include "v2_fonts.hpp"
#include "v2_cpu_guard.hpp"
#include "v2_storage.hpp"
#include "v2_trace.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include <atomic>
#include <cstring>
#include <new>
#include <initializer_list>
#include <sys/stat.h>

// Link only the TrueType, SFNT and grayscale modules from the pinned FreeType.
struct FT_Driver_ClassRec_;
struct FT_Renderer_Class_;
extern "C" {
extern const FT_Module_Class sfnt_module_class;
extern const FT_Module_Class psnames_module_class;
extern const FT_Driver_ClassRec_ tt_driver_class;
extern const FT_Renderer_Class_ ft_smooth_renderer_class;
}

namespace v2::fonts {
namespace {
constexpr unsigned roles=unsigned(Role::Count);
// Library and LibraryNumber have no entries in first_frame.inc, so every glyph
// is rasterised from the TF card. Library mirrors Detail at 16 px and
// LibraryNumber is reserved for the map speed dial.
constexpr unsigned sizes[]={16,16,18,20,24,28,72,29,20,20,18,14,18,16,48};
static_assert(sizeof(sizes)/sizeof(*sizes)==roles);
lv_font_t faces[roles]{};
struct Key { uint32_t cp; unsigned role; };
struct Glyph {
    Key key;
    uint32_t offset;
    uint8_t w,h,advance;
    int8_t left,bottom;
};
// Immutable A4 subset, generated with the same FreeType flags as raster().
extern const uint8_t builtin_pixels[] asm("_binary_first_frame_a4_start");
constexpr Glyph builtin[]={
#include "first_frame.inc"
};
constexpr unsigned builtin_count=sizeof(builtin)/sizeof(*builtin);
constexpr bool ordered()
{
    for (unsigned i=1;i<builtin_count;++i) {
        const auto a=builtin[i-1].key,b=builtin[i].key;
        if (a.role>b.role || (a.role==b.role && a.cp>=b.cp)) return false;
    }
    return true;
}
static_assert(ordered());
unsigned find_builtin(Key key)
{
    // Alias only matching size and weight. Preserve the original role for TF misses.
    switch (Role(key.role)) {
        case Role::Status: key.role=unsigned(Role::Detail); break;
        case Role::Body: key.role=unsigned(Role::Button); break;
        case Role::Selected: key.role=unsigned(Role::Section); break;
        default: break;
    }
    unsigned lo=0,hi=builtin_count;
    while (lo<hi) {
        const unsigned mid=lo+(hi-lo)/2;
        const auto k=builtin[mid].key;
        if (k.role==key.role && k.cp==key.cp) return mid;
        if (k.role<key.role || (k.role==key.role && k.cp<key.cp)) lo=mid+1;
        else hi=mid;
    }
    return builtin_count;
}
constexpr unsigned limit=768;
constexpr unsigned budget=256*1024;
// gray_raster_render alone needs 16,512 bytes on P4, plus its callers.
constexpr unsigned worker_stack_bytes=32*1024;
struct Cache {
    Glyph glyphs[limit];
    uint8_t pixels[budget-sizeof(Glyph)*limit];
};
static_assert(sizeof(Cache)<=budget);
Cache *cache;
unsigned count, used;
uint32_t generation;
bool dormant, retiring;
constexpr unsigned batch=128;
Key requests[batch];
unsigned queued;
struct Job {
    Key keys[batch];
    unsigned n, count, used;
    bool absent;
};
Job job;
enum class Work { Idle, Loading, Done };
std::atomic<Work> work{Work::Idle};
constexpr const char *paths[]={
    CONFIG_BSP_SD_MOUNT_POINT "/fonts/chinese.ttf",
    CONFIG_BSP_SD_MOUNT_POINT "/fonts/chinese_bold.ttf",
    CONFIG_BSP_SD_MOUNT_POINT "/fonts/number.ttf",
    CONFIG_BSP_SD_MOUNT_POINT "/fonts/english.ttf"
};
constexpr uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
void *allocate(FT_Memory,long n) { return n>0 ? heap_caps_malloc(n,caps) : nullptr; }
void discard(FT_Memory,void *p) { heap_caps_free(p); }
void *resize(FT_Memory,long,long n,void *p)
{
    return n>0 ? heap_caps_realloc(p,n,caps) : nullptr;
}
bool equal(Key a,Key b) { return a.cp==b.cp && a.role==b.role; }

bool describe(const lv_font_t *face,lv_font_glyph_dsc_t *out,uint32_t cp,uint32_t)
{
    if (cp<32 || (cp>=0xe000 && cp<=0xf8ff)) return false;
    Key key{cp,unsigned(face-faces)};
    const unsigned index=find_builtin(key);
    auto publish=[out](const Glyph &g,unsigned id) {
        if (!g.advance) return false;
        out->adv_w=g.advance;
        out->box_w=g.w;
        out->box_h=g.h;
        out->ofs_x=g.left;
        out->ofs_y=g.bottom;
        out->format=LV_FONT_GLYPH_FORMAT_A8;
        out->stride=0;
        out->is_placeholder=0;
        out->gid.index=id;
        return true;
    };
    if (index<builtin_count) return publish(builtin[index],limit+index);
    if (dormant || retiring) return false;
    for (unsigned i=0;i<count;++i) {
        const Glyph &g=cache->glyphs[i];
        if (equal(g.key,key)) return publish(g,i);
    }
    if (queued==batch || count==limit) return false;
    for (unsigned i=0;i<queued;++i) if (equal(requests[i],key)) return false;
    requests[queued++]=key;
    return false;
}
const void *bitmap(lv_font_glyph_dsc_t *d,lv_draw_buf_t *buf)
{
    const unsigned id=d->gid.index;
    const bool fixed=id>=limit;
    if (!buf || (fixed?id-limit>=builtin_count:!cache || id>=count)) return nullptr;
    const auto &g=fixed?builtin[id-limit]:cache->glyphs[id];
    if (buf->header.stride<g.w || buf->header.h<g.h) return nullptr;
    const uint8_t *src=(fixed?builtin_pixels:cache->pixels)+g.offset;
    for (unsigned y=0;y<g.h;++y) {
        auto *dst=buf->data+y*buf->header.stride;
        for (unsigned x=0;x<g.w;++x)
            dst[x]=uint8_t(((src[x/2]>>(x%2 ? 0 : 4))&15)*17);
        src+=(g.w+1)/2;
    }
    return buf;
}

void raster(FT_Face ft,Glyph &g)
{
    const unsigned size=sizes[g.key.role];
    if (!ft || FT_Set_Pixel_Sizes(ft,0,size)) return;
    const auto index=FT_Get_Char_Index(ft,g.key.cp);
    if (!index || FT_Load_Glyph(ft,index,FT_LOAD_NO_HINTING|FT_LOAD_NO_BITMAP|FT_LOAD_RENDER)) return;
    auto slot=ft->glyph;
    const auto &b=slot->bitmap;
    const long advance=(slot->advance.x+32)/64;
    const int bottom=slot->bitmap_top-int(b.rows);
    if (advance<=0 || advance>long(size+4) || b.width>size+8 || b.rows>size+8 ||
        b.pitch<int(b.width) || b.pixel_mode!=FT_PIXEL_MODE_GRAY ||
        bottom< -100 || bottom>100 || slot->bitmap_left< -100 || slot->bitmap_left>100) return;
    const bool speed=g.key.role==unsigned(Role::LibraryNumber);
    // Keep three digits within 90 px. Fall back to the built-in large digits
    // if a custom TF face is too wide for this dial.
    if (speed && b.width>29) return;
    const unsigned width=b.width+(speed?1:0);
    const unsigned stride=(width+1)/2;
    if (job.used+stride*b.rows>sizeof(cache->pixels)) return;
    g.offset=job.used;
    g.w=width;
    g.h=b.rows;
    g.left=slot->bitmap_left;
    g.bottom=bottom;
    g.advance=advance;
    if (speed) {
        g.advance=g.key.cp=='-'?22:30;
        g.left=(int(g.advance)-int(width))/2;
    }
    if (g.key.role==unsigned(Role::Clock) && g.key.cp>='0' && g.key.cp<='9') {
        g.advance=46;
        g.left=(46-int(g.w))/2;
    }
    for (unsigned y=0;y<b.rows;++y) {
        auto *src=b.buffer+y*b.pitch;
        auto *dst=cache->pixels+job.used;
        if (speed) {
            // Thicken once during rasterisation, without a second draw pass.
            for (unsigned x=0;x<width;++x) {
                uint8_t alpha=x<b.width?src[x]:0;
                if (x && src[x-1]>alpha) alpha=src[x-1];
                if (x&1) dst[x/2]|=alpha>>4;
                else dst[x/2]=alpha&0xf0;
            }
        } else {
            for (unsigned x=0;x<b.width;x+=2)
                dst[x/2]=(src[x]&0xf0) | (x+1<b.width ? src[x+1]>>4 : 0);
        }
        job.used+=stride;
    }
}

unsigned preferred(Key key)
{
    auto role=Role(key.role);
    if (role==Role::Clock || role==Role::Number || role==Role::LibraryNumber) return 2;
    if (role==Role::Menu || role==Role::Title || role==Role::Date ||
        role==Role::Section || role==Role::Selected) return 1;
    return key.cp<128 ? 3 : 0;
}

esp_err_t load()
{
    if (!job.count) {
        struct stat info{};
        job.absent=true;
        for (auto path:paths) {
            if (stat(path,&info)==0 && S_ISREG(info.st_mode) && info.st_size>0) {
                job.absent=false;
                break;
            }
        }
        if (job.absent) return ESP_ERR_NOT_FOUND;
        // No published glyphs reference the cache during the first allocation.
        if (!cache) {
            void *p=heap_caps_malloc(sizeof(Cache),caps);
            if (!p) return ESP_ERR_NO_MEM;
            cache=new(p) Cache;
        }
    }
    FT_MemoryRec_ mem{nullptr,allocate,discard,resize};
    FT_Library lib=nullptr;
    if (FT_New_Library(&mem,&lib)) return ESP_ERR_NO_MEM;
    if (FT_Add_Module(lib,&psnames_module_class) || FT_Add_Module(lib,&sfnt_module_class) ||
        FT_Add_Module(lib,reinterpret_cast<const FT_Module_Class *>(&tt_driver_class)) ||
        FT_Add_Module(lib,reinterpret_cast<const FT_Module_Class *>(&ft_smooth_renderer_class))) {
        FT_Done_Library(lib);
        return ESP_FAIL;
    }
    unsigned first=job.count;
    for (unsigned i=0;i<job.n && job.count<limit;++i) {
        unsigned j=0;
        while (j<job.count && !equal(cache->glyphs[j].key,job.keys[i])) ++j;
        if (j==job.count) {
            Glyph &g=cache->glyphs[job.count++];
            g={};
            g.key=job.keys[i];
        }
    }
    // One file open at a time. The regular Chinese face also fills missing Latin glyphs.
    bool opened=false;
    for (unsigned i : {1u,2u,3u,0u}) {
        FT_Face ft=nullptr;
        for (unsigned j=first;j<job.count;++j) {
            auto &g=cache->glyphs[j];
            if (g.advance || (i && preferred(g.key)!=i)) continue;
            if (!ft) {
                if (FT_New_Face(lib,paths[i],0,&ft)) break;
                opened=true;
            }
            raster(ft,g);
            if ((j-first)%16==15) vTaskDelay(1);
        }
        if (ft) FT_Done_Face(ft);
    }
    FT_Done_Library(lib);
    return opened ? ESP_OK : ESP_ERR_NOT_FOUND;
}
void worker(void *)
{
    {
        trace::Scope op({"system","fonts","font_load"});
        op.result=load();
        if (op.result!=ESP_OK && !job.count) job.absent=true;
    }
    storage::release_fonts();
    static unsigned lowest=worker_stack_bytes;
    const unsigned remaining=uxTaskGetStackHighWaterMark(nullptr);
    if (remaining<lowest) {
        lowest=remaining;
        ESP_LOGI("v2_fonts","minimum free stack: %u bytes",lowest);
    }
    work.store(Work::Done);
    vTaskDelete(nullptr);
}

void clear()
{
    if (cache) heap_caps_free(cache);
    cache=nullptr;
    count=used=queued=0;
    dormant=retiring=false;
}
}

const lv_font_t *face(Role role,const lv_font_t *fallback)
{
    auto &f=faces[unsigned(role)];
    if (!f.get_glyph_dsc) {
        f.get_glyph_dsc=describe;
        f.get_glyph_bitmap=bitmap;
        f.line_height=fallback->line_height;
        f.base_line=fallback->base_line;
        f.fallback=fallback;
    }
    return &f;
}

void reset()
{
    if (work.load()==Work::Loading) { retiring=true; return; }
    work.store(Work::Idle);
    clear();
}

void poll()
{
    if (!cpu_guard::ready()) return;
    const auto state=work.load();
    if (state==Work::Loading) return;
    const auto epoch=storage::font_epoch();
    if (retiring || epoch!=generation) {
        clear();
        generation=epoch;
        work.store(Work::Idle);
        lv_obj_report_style_change(nullptr);
        return;
    }
    if (state==Work::Done) {
        const bool changed=job.count!=count;
        count=job.count;
        used=job.used;
        work.store(Work::Idle);
        if (job.absent) { clear(); dormant=true; }
        if (changed && !dormant) lv_obj_report_style_change(nullptr);
        return;
    }
    if (!queued || dormant || !storage::claim_fonts(epoch)) return;
    // Redraw during a batch can queue the same key twice.
    unsigned unique=0;
    for (unsigned i=0;i<queued;++i) {
        unsigned j=0;
        while (j<count && !equal(cache->glyphs[j].key,requests[i])) ++j;
        if (j==count) requests[unique++]=requests[i];
    }
    queued=unique;
    if (!queued) { storage::release_fonts(); return; }
    job.count=count;
    job.used=used;
    job.n=queued;
    job.absent=false;
    std::memcpy(job.keys,requests,queued*sizeof(Key));
    queued=0;
    work.store(Work::Loading);
    if (xTaskCreatePinnedToCore(worker,"v2_fonts",worker_stack_bytes,nullptr,1,nullptr,0)!=pdPASS) {
        work.store(Work::Idle);
        storage::release_fonts();
        if (!count) { clear(); dormant=true; }
        else queued=job.n;
    }
}
}
