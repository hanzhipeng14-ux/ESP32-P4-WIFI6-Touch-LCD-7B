#include "map_cache.hpp"
#include "v2_storage.hpp"
#include "v2_trace.hpp"
#include "esp_rom_crc.h"
#include "sdkconfig.h"
#include <cstdio>
#include <cmath>
#include <cstring>
#include <cerrno>

namespace v2::maps {
namespace {
constexpr char file[]=CONFIG_BSP_SD_MOUNT_POINT "/sys/cache/mapprev.bin";
constexpr char temp[]=CONFIG_BSP_SD_MOUNT_POINT "/sys/cache/mapprev.tmp";
struct Header {
    uint32_t magic;
    int32_t z;
    double x,y;
    uint32_t crc;
};
constexpr uint32_t magic=0x31564d50;
uint32_t checksum(const Header &h,const uint8_t *p)
{
    uint32_t v=esp_rom_crc32_le(0,reinterpret_cast<const uint8_t *>(&h),offsetof(Header,crc));
    return esp_rom_crc32_le(v,p,Preview::bytes);
}
struct Access {
    bool held=storage::claim_files();
    ~Access() { if (held) storage::release_files(); }
};
}

// Sample only the visible RGB888 tile area, excluding UI and live GPS.
bool capture(Cache &c,uint8_t *pixels)
{
    int ready=c.ready;
    if (!ready || ready!=c.count || !pixels) return false;
    for (int i=0;i<ready;++i) {
        const auto &s=c.slots[i];
        int x=s.tile.left,y=s.tile.top;
        for (int v=y<0?-y:(y&1);v<side && y+v<556;v+=2) {
            int u=x<0?-x:(x&1);
            if (u>=side || x+u>=1024) continue;
            auto *out=pixels+((y+v)/2*Preview::w+(x+u)/2)*3;
            auto *in=s.pixels+(v*side+u)*3;
            for (int i=0;u+2*i<side && x+u+2*i<1024;++i) memcpy(out+i*3,in+i*6,3);
        }
    }
    return true;
}
void read_preview(Cache &c)
{
    trace::Scope t({"map","storage","map_prev_read"},c.parent);
    Access lock;
    if (!lock.held) { t.result=ESP_ERR_INVALID_STATE; return; }
    auto *f=fopen(file,"rb");
    if (!f) { t.result=errno==ENOENT?ESP_ERR_NOT_FOUND:ESP_FAIL; return; }
    Header h{};
    auto &p=c.prior;
    bool ok=fread(&h,1,sizeof h,f)==sizeof h && h.magic==magic && h.z>=3 && h.z<=18 &&
        h.x>=0 && h.x<1 && h.y>=0 && h.y<=1;
    if (ok) {
        p.pixels=c.memory.take(Preview::bytes);
        ok=p.pixels && fread(p.pixels,1,Preview::bytes,f)==Preview::bytes &&
            checksum(h,p.pixels)==h.crc;
    }
    fclose(f);
    if (!ok) {
        c.memory.drop(p.pixels,Preview::bytes);
        t.result=ESP_ERR_INVALID_RESPONSE;
        return;
    }
    p.camera={h.x,h.y,h.z};
    p.available=true;
}
void write_preview(Cache &c,uint8_t *scratch)
{
    trace::Scope t({"map","storage","map_prev_save"},c.parent);
    Access lock;
    if (!lock.held) { t.result=ESP_ERR_INVALID_STATE; return; }
    memset(scratch,0,Preview::bytes);
    if (!capture(c,scratch) || c.cancel) { t.result=ESP_ERR_INVALID_STATE; return; }
    Header h{magic,c.camera.z,c.camera.x,c.camera.y,0};
    h.crc=checksum(h,scratch);
    // Do not overwrite an unrelated file using the same cache name.
    const char *paths[]={file,temp};
    for (auto path:paths) {
        auto *old=fopen(path,"rb");
        if (!old) {
            if (errno!=ENOENT) { t.result=ESP_FAIL; return; }
            continue;
        }
        uint32_t signature{};
        bool owned=fread(&signature,1,sizeof signature,old)==sizeof signature && signature==magic;
        fclose(old);
        if (!owned) { t.result=ESP_ERR_INVALID_STATE; return; }
    }
    auto *f=fopen(temp,"wb");
    if (!f) { t.result=ESP_FAIL; return; }
    bool ok=fwrite(&h,1,sizeof h,f)==sizeof h && fwrite(scratch,1,Preview::bytes,f)==Preview::bytes;
    if (fclose(f)!=0 || !ok || c.cancel) {
        remove(temp);
        t.result=ESP_FAIL;
        return;
    }
    if (remove(file)!=0 && errno!=ENOENT) { t.result=ESP_FAIL; return; }
    if (rename(temp,file)!=0) t.result=ESP_FAIL;
}
}
