#include "pack.hpp"
#include "map_decode.hpp"
#include "v2_storage.hpp"
#include "v2_trace.hpp"
#include "esp_rom_crc.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <unistd.h>
#include <sys/stat.h>
#include <new>

namespace v2::maps::store {
constexpr uint32_t magic=0x314b5056; // VPK1, little endian
struct Entry { uint32_t offset,size,stamp,crc; };
struct Bank {
    uint32_t tag,layer,z,bx,by,generation,end;
    uint8_t reserved[4064];
    Entry entries[1024];
    uint32_t crc;
};
Window::~Window() { heap_caps_free(banks); }
namespace {
static_assert(sizeof(Entry)==16 && sizeof(Bank)==20480);
constexpr unsigned dataStart=2*sizeof(Bank);
constexpr uint32_t limitBytes=0x7fff0000;
uint32_t crc(const void *data,size_t n)
{
    return esp_rom_crc32_le(0,static_cast<const uint8_t *>(data),n);
}
bool valid(const Bank &b,Key k,long length)
{
    return b.tag==magic && b.layer==k.layer && b.z==k.z && b.bx==k.x/32 && b.by==k.y/32 &&
        b.generation && b.end>=dataStart && b.end<=limitBytes && b.end<=length &&
        b.crc==crc(&b,offsetof(Bank,crc));
}
bool sync_file(FILE *f,uint32_t parent)
{
    trace::Scope t({"map","storage","map_tf_sync"},parent);
    if (fflush(f)==0 && fsync(fileno(f))==0) return true;
    t.result=ESP_FAIL;
    return false;
}
struct Pack {
    explicit Pack(storage::Owner owner):held(storage::claim_files(owner)) {}
    bool held;
    FILE *f{};
    Bank *bank{};
    int current{};
    Window *window{};
    ~Pack() {
        if (f) fclose(f);
        if (!window) heap_caps_free(bank);
        if (held) storage::release_files(false);
    }
    esp_err_t open(Key k,bool write,uint32_t parent)
    {
        if (!held) return ESP_ERR_INVALID_STATE;
        if (k.layer>=6 || k.z<3 || k.z>18 || k.x>=(1u<<k.z) || k.y>=(1u<<k.z))
            return ESP_ERR_INVALID_ARG;
        char path[128];
        int n=snprintf(path,sizeof path,CONFIG_BSP_SD_MOUNT_POINT "/maps/tdt/%s/z%u/%u/%u.pak",
            maps::layer(Style(k.layer/2),k.layer%2),unsigned(k.z),unsigned(k.x/32),unsigned(k.y/32));
        if (n<0 || n>=int(sizeof path)) return ESP_ERR_INVALID_SIZE;
        f=fopen(path,write?"r+b":"rb");
        if (!f && errno!=ENOENT) return ESP_FAIL;
        if (!f && !write) return ESP_ERR_NOT_FOUND;
        if (window) bank=window->banks;
        if (!bank) {
            auto *mem=reserve(sizeof(Bank)*2);
            if (!mem) return ESP_ERR_NO_MEM;
            bank=new(mem) Bank[2]{};
            if (window) window->banks=bank;
        }
        if (!f) {
            for (char *p=path+strlen(CONFIG_BSP_SD_MOUNT_POINT)+1;*p;++p) if (*p=='/') {
                *p=0;
                if (mkdir(path,0755)!=0 && errno!=EEXIST) return ESP_FAIL;
                *p='/';
            }
            f=fopen(path,"wb");
            if (!f) return ESP_FAIL;
            auto &b=bank[0];
            b.tag=magic; b.layer=k.layer; b.z=k.z; b.bx=k.x/32; b.by=k.y/32;
            b.generation=1; b.end=dataStart; b.crc=crc(&b,offsetof(Bank,crc));
            if (fwrite(bank,1,dataStart,f)!=dataStart || !sync_file(f,parent)) return ESP_FAIL;
            return ESP_OK;
        }
        if (fseek(f,0,SEEK_END)) return ESP_FAIL;
        long length=ftell(f);
        if (length<long(dataStart)) return ESP_ERR_INVALID_SIZE;
        if (window && window->epoch==storage::font_epoch() &&
            valid(bank[window->current],k,length)) {
            current=window->current;
            return ESP_OK;
        }
        if (window) window->epoch=0;
        if (fseek(f,0,SEEK_SET) || fread(bank,1,dataStart,f)!=dataStart) return ESP_FAIL;
        bool a=valid(bank[0],k,length),b=valid(bank[1],k,length);
        if (!a && !b) return ESP_ERR_INVALID_CRC;
        current=b && (!a || bank[1].generation>bank[0].generation);
        if (window) {
            window->current=current;
            window->epoch=storage::font_epoch();
        }
        return ESP_OK;
    }
};
}
esp_err_t read_pack(Window &window,Key k,uint8_t *dst,size_t &size,uint32_t parent)
{
    Pack p(storage::Owner::Tiles);
    p.window=&window;
    auto err=p.open(k,false,parent);
    if (err) return err;
    const auto &b=p.bank[p.current];
    const auto &e=b.entries[k.slot()];
    if (!e.size) return ESP_ERR_NOT_FOUND;
    if (e.offset<dataStart || e.offset>b.end || e.size>input_limit || e.size>b.end-e.offset)
        return ESP_ERR_INVALID_SIZE;
    if (fseek(p.f,e.offset,SEEK_SET) || fread(dst,1,e.size,p.f)!=e.size) return ESP_FAIL;
    if (crc(dst,e.size)!=e.crc) return ESP_ERR_INVALID_CRC;
    size=e.size;
    return ESP_OK;
}
esp_err_t write_pack(Item *first,const Stop &stop,uint32_t parent,unsigned &written)
{
    Pack p(storage::Owner::Write);
    auto err=p.open(first->key,true,parent);
    if (err) return err;
    auto &b=p.bank[p.current];
    if (b.generation==UINT32_MAX || fseek(p.f,b.end,SEEK_SET)) return ESP_FAIL;
    // Uncommitted bytes, if any, start at the previous committed end.
    for (auto *it=first;it;it=it->next) {
        if (!first->key.samePack(it->key)) continue;
        if (written && written+it->size>quantum) break;
        if (it->size>limitBytes-b.end) return ESP_ERR_INVALID_SIZE;
        uint32_t pos=0;
        while (pos<it->size) {
            if (stop.paused()) return ESP_ERR_TIMEOUT;
            size_t chunk=it->size-pos;
            if (chunk>quantum) chunk=quantum;
            if (fwrite(it->data()+pos,1,chunk,p.f)!=chunk) return ESP_FAIL;
            pos+=chunk;
        }
        b.entries[it->key.slot()]={b.end,it->size,uint32_t(time(nullptr)),crc(it->data(),it->size)};
        b.end+=it->size;
        written+=it->size;
        it->staged=true;
    }
    if (stop.paused()) return ESP_ERR_TIMEOUT;
    if (!sync_file(p.f,parent)) return ESP_FAIL;
    if (stop.paused()) return ESP_ERR_TIMEOUT;
    ++b.generation;
    b.crc=crc(&b,offsetof(Bank,crc));
    if (fseek(p.f,(1-p.current)*sizeof(Bank),SEEK_SET) ||
        fwrite(&b,1,sizeof b,p.f)!=sizeof b || !sync_file(p.f,parent)) return ESP_FAIL;
    return ESP_OK;
}
}
