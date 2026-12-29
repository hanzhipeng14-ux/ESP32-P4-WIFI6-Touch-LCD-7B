#include "v2_fonts.hpp"
#include "font_probe.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "v2_storage.hpp"
#include "v2_trace.hpp"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include <atomic>
#include <cerrno>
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

#ifdef TF_FONT_LINK_ONLY
// Constant relocations only. No constructors, callbacks, TF access or task creation.
struct FontLinkProbe {
    decltype(&FT_New_Library) library;
    decltype(&FT_Add_Module) add;
    decltype(&FT_New_Face) open;
    decltype(&FT_Set_Pixel_Sizes) size;
    decltype(&FT_Get_Char_Index) index;
    decltype(&FT_Load_Glyph) glyph;
    decltype(&FT_Done_Face) close;
    decltype(&FT_Done_Library) done;
    const void *modules[4];
};
extern "C" const FontLinkProbe p4_font_link_probe = {
    &FT_New_Library, &FT_Add_Module, &FT_New_Face, &FT_Set_Pixel_Sizes,
    &FT_Get_Char_Index, &FT_Load_Glyph, &FT_Done_Face, &FT_Done_Library,
    {&psnames_module_class, &sfnt_module_class, &tt_driver_class, &ft_smooth_renderer_class}
};

namespace v2::fonts {
namespace {
enum class Phase { Pending, Running, Finished, Reported };
std::atomic<Phase> phase{Phase::Pending};
constexpr uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
void *allocate(FT_Memory,long n) { return n>0 ? heap_caps_malloc(n,caps) : nullptr; }
void discard(FT_Memory,void *p) { heap_caps_free(p); }
void *resize(FT_Memory,long,long n,void *p)
{
    return n>0 ? heap_caps_realloc(p,n,caps) : nullptr;
}
void report(const char *stage,const int16_t *cpu)
{
    ESP_LOGI("fonts","%s cpu_permille=%d/%d free_ram=%u dma=%u psram=%u",stage,
             int(cpu[0]),int(cpu[1]),
             unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),
             unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA|MALLOC_CAP_8BIT)),
             unsigned(heap_caps_get_free_size(caps)));
}
esp_err_t check_faces()
{
    static constexpr struct { const char *path; uint32_t cp; unsigned size; } tests[]={
        {CONFIG_BSP_SD_MOUNT_POINT "/fonts/chinese.ttf",0x8bbe,20},
        {CONFIG_BSP_SD_MOUNT_POINT "/fonts/chinese_bold.ttf",0x7f6e,26},
        {CONFIG_BSP_SD_MOUNT_POINT "/fonts/number.ttf",'8',72},
        {CONFIG_BSP_SD_MOUNT_POINT "/fonts/english.ttf",'A',16}
    };
    FT_MemoryRec_ mem{nullptr,allocate,discard,resize};
    FT_Library lib=nullptr;
    if (FT_New_Library(&mem,&lib)) return ESP_ERR_NO_MEM;
    esp_err_t result=ESP_OK;
    if (FT_Add_Module(lib,&psnames_module_class) || FT_Add_Module(lib,&sfnt_module_class) ||
        FT_Add_Module(lib,reinterpret_cast<const FT_Module_Class *>(&tt_driver_class)) ||
        FT_Add_Module(lib,reinterpret_cast<const FT_Module_Class *>(&ft_smooth_renderer_class))) {
        FT_Done_Library(lib);
        return ESP_FAIL;
    }
    unsigned mask=0,bit=1;
    for (const auto &test:tests) {
        struct stat info{};
        if (stat(test.path,&info)!=0) {
            if (errno!=ENOENT) result=ESP_FAIL;
            else if (result==ESP_OK) result=ESP_ERR_NOT_FOUND;
        } else {
            FT_Face ft=nullptr;
            if (!S_ISREG(info.st_mode) || FT_New_Face(lib,test.path,0,&ft)) result=ESP_FAIL;
            else {
                const auto glyph=FT_Get_Char_Index(ft,test.cp);
                if (!glyph || FT_Set_Pixel_Sizes(ft,0,test.size) ||
                    FT_Load_Glyph(ft,glyph,FT_LOAD_NO_HINTING|FT_LOAD_NO_BITMAP|FT_LOAD_RENDER) ||
                    !ft->glyph->bitmap.buffer) result=ESP_FAIL;
                else mask|=bit;
                FT_Done_Face(ft);
            }
        }
        bit<<=1;
    }
    FT_Done_Library(lib);
    ESP_LOGI("fonts","P2 glyph success mask=0x%x",mask);
    return result;
}
void probe_worker(void *)
{
    {
        trace::Scope op({"system","fonts","font_load"});
        const auto started=esp_timer_get_time();
        const auto before=uxTaskGetStackHighWaterMark(nullptr);
        op.result=check_faces();
        storage::release_files();
        ESP_LOGI("fonts","P2 result=%d us=%lld stack_min_before_after=%u/%u",int(op.result),
                 (long long)(esp_timer_get_time()-started),unsigned(before),
                 unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    }
    phase.store(Phase::Finished);
    vTaskDelete(nullptr);
}
}
void probe_sample(int64_t now,const int16_t *cpu)
{
    const auto state=phase.load();
    if (state==Phase::Finished) {
        report("after",cpu);
        phase.store(Phase::Reported);
        return;
    }
    if (state!=Phase::Pending || now<10000000) return;
    phase.store(Phase::Reported);
    if (!storage::claim_files()) {
        trace::Scope skip({"system","fonts","font_skip"});
        skip.result=ESP_ERR_INVALID_STATE;
        ESP_LOGW("fonts","P2 skipped: TF unavailable or busy");
        return;
    }
    report("before",cpu);
    phase.store(Phase::Running);
    if (xTaskCreatePinnedToCore(probe_worker,"v2_fonts",12288,nullptr,1,nullptr,0)!=pdPASS) {
        storage::release_files();
        phase.store(Phase::Reported);
        trace::Scope failed({"system","fonts","font_load"});
        failed.result=ESP_ERR_NO_MEM;
        ESP_LOGE("fonts","P2 task creation failed");
    }
}
}
#else
namespace v2::fonts {
namespace {
constexpr unsigned roles=unsigned(Role::Count);
constexpr unsigned sizes[]={16,16,20,22,26,28,72,29,20};
static_assert(sizeof(sizes)/sizeof(*sizes)==roles);
lv_font_t faces[roles]{};
struct Key { uint32_t cp; unsigned role; };
struct Glyph {
    Key key;
    uint32_t offset;
    uint8_t w,h,advance;
    int8_t left,bottom;
};
constexpr unsigned limit=768;
constexpr unsigned budget=256*1024;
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
    if (cp<32 || (cp>=0xe000 && cp<=0xf8ff) || dormant || retiring) return false;
    Key key{cp,unsigned(face-faces)};
    for (unsigned i=0;i<count;++i) {
        const Glyph &g=cache->glyphs[i];
        if (!equal(g.key,key)) continue;
        if (!g.advance) return false;
        out->adv_w=g.advance;
        out->box_w=g.w;
        out->box_h=g.h;
        out->ofs_x=g.left;
        out->ofs_y=g.bottom;
        out->format=LV_FONT_GLYPH_FORMAT_A8;
        out->stride=0;
        out->is_placeholder=0;
        out->gid.index=i;
        return true;
    }
    if (queued==batch || count==limit) return false;
    for (unsigned i=0;i<queued;++i) if (equal(requests[i],key)) return false;
    requests[queued++]=key;
    return false;
}
const void *bitmap(lv_font_glyph_dsc_t *d,lv_draw_buf_t *buf)
{
    if (!buf || d->gid.index>=count) return nullptr;
    const auto &g=cache->glyphs[d->gid.index];
    if (buf->header.stride<g.w || buf->header.h<g.h) return nullptr;
    const uint8_t *src=cache->pixels+g.offset;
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
    const unsigned stride=(b.width+1)/2;
    if (job.used+stride*b.rows>sizeof(cache->pixels)) return;
    g.offset=job.used;
    g.w=b.width;
    g.h=b.rows;
    g.left=slot->bitmap_left;
    g.bottom=bottom;
    g.advance=advance;
    if (g.key.role==unsigned(Role::Clock) && g.key.cp>='0' && g.key.cp<='9') {
        g.advance=46;
        g.left=(46-int(g.w))/2;
    }
    for (unsigned y=0;y<b.rows;++y) {
        auto *src=b.buffer+y*b.pitch;
        auto *dst=cache->pixels+job.used;
        for (unsigned x=0;x<b.width;x+=2)
            dst[x/2]=(src[x]&0xf0) | (x+1<b.width ? src[x+1]>>4 : 0);
        job.used+=stride;
    }
}

unsigned preferred(Key key)
{
    auto role=Role(key.role);
    if (role==Role::Clock || role==Role::Number) return 2;
    if (role==Role::Menu || role==Role::Title || role==Role::Date) return 1;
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
    }
    FT_MemoryRec_ mem{nullptr,allocate,discard,resize};
    FT_Library lib=nullptr;
    if (FT_New_Library(&mem,&lib)) return ESP_ERR_NO_MEM;
    FT_Add_Module(lib,&psnames_module_class);
    FT_Add_Module(lib,&sfnt_module_class);
    FT_Add_Module(lib,reinterpret_cast<const FT_Module_Class *>(&tt_driver_class));
    FT_Add_Module(lib,reinterpret_cast<const FT_Module_Class *>(&ft_smooth_renderer_class));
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
    }
    storage::release_fonts();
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
    if (!cache) {
        void *p=heap_caps_malloc(sizeof(Cache),caps);
        if (p) cache=new(p) Cache;
    }
    if (!cache) {
        storage::release_fonts();
        dormant=true;
        return;
    }
    job.count=count;
    job.used=used;
    job.n=queued;
    job.absent=false;
    std::memcpy(job.keys,requests,queued*sizeof(Key));
    queued=0;
    work.store(Work::Loading);
    if (xTaskCreatePinnedToCore(worker,"v2_fonts",12288,nullptr,1,nullptr,0)!=pdPASS) {
        work.store(Work::Idle);
        storage::release_fonts();
        if (!count) { clear(); dormant=true; }
        else queued=job.n;
    }
}
}
#endif
