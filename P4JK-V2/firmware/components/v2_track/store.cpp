#include "track.hpp"
#include "esp_rom_crc.h"
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdlib>
#include <cerrno>
#include <cstddef>
namespace v2::track {
constexpr uint32_t magic=0x314b5254;
int day(int64_t utc)
{
    time_t t=utc/1000+28800;
    tm value{};
    gmtime_r(&t,&value);
    return (value.tm_year+1900)*10000+(value.tm_mon+1)*100+value.tm_mday;
}
static uint32_t header_crc(const Header &h)
{
    return esp_rom_crc32_le(0,reinterpret_cast<const uint8_t *>(&h),offsetof(Header,header_crc));
}
static uint32_t sum(const Block &b)
{
    auto crc=esp_rom_crc32_le(0,reinterpret_cast<const uint8_t *>(&b.h),offsetof(Header,crc));
    return esp_rom_crc32_le(crc,reinterpret_cast<const uint8_t *>(b.rows),b.h.count*sizeof(Point));
}
static bool write_block(const Block &b)
{
    Access lock(storage::Owner::Record);
    if (!lock.ok) return false;
    char folder[96],path[160],temp[168];
    mkdir(root,0755);
    snprintf(folder,sizeof folder,"%s/%08d",root,day(b.rows[0].utc));
    if (mkdir(folder,0755) && errno!=EEXIST) return false;
    snprintf(path,sizeof path,"%s/%016llx-%08x.trk",folder,(unsigned long long)b.h.session,unsigned(b.h.first));
    snprintf(temp,sizeof temp,"%s.tmp",path);
    struct stat st{};
    if (!stat(path,&st) || errno!=ENOENT) return false;
    FILE *f=fopen(temp,"wb");
    if (!f) return false;
    bool ok=fwrite(&b.h,sizeof b.h,1,f)==1 && fwrite(b.rows,sizeof(Point),b.h.count,f)==b.h.count &&
            fflush(f)==0 && fsync(fileno(f))==0;
    if (fclose(f)) ok=false;
    return ok && !rename(temp,path);
}
bool save(State &s,unsigned n)
{
    const unsigned begin=s.out.load();
    auto *b=alloc<Block>();
    trace::Scope op({"track","store","trk_save"});
    if (!b) { op.result=ESP_ERR_NO_MEM; return false; }
    auto &h=b->h;
    h.magic=magic;
    h.session=s.session;
    h.start=s.start;
    h.first=begin+1;
    h.north=-900000000; h.south=900000000;
    h.east=-1800000000; h.west=1800000000;
    for (unsigned i=0;i<n && i<batch;i++) {
        const auto &p=s.points[(begin+i)%capacity];
        if (i && day(p.utc)!=day(b->rows[0].utc)) break;
        b->rows[h.count++]=p;
        if (p.lat>h.north) h.north=p.lat;
        if (p.lat<h.south) h.south=p.lat;
        if (p.lon>h.east) h.east=p.lon;
        if (p.lon<h.west) h.west=p.lon;
    }
    h.crc=sum(*b);
    h.header_crc=header_crc(h);
    const bool ok=write_block(*b);
    if (ok) {
        // Keep the last few unsent points independent of ring reuse. A long
        // offline backlog is reconciled from TF once connectivity returns.
        if (s.sent<begin+h.count) {
            const auto pending=begin+h.count-s.sent;
            if (online && s.sent>=begin && pending<=chunk && !s.tail_n) {
                memcpy(s.tail,b->rows+(s.sent-begin),pending*sizeof(Point));
                s.tail_n=pending;
            } else sync_now=true;
        }
        s.out=begin+h.count;
        invalidate_history();
    } else op.result=ESP_FAIL;
    heap_caps_free(b);
    return ok;
}
// Close the TF lease before any network activity. A cursor is valid for one pass.
Read next(Cursor &c,Block &b,int oldest,int newest,bool (*filter)(const Header &))
{
    Access lock(filter?storage::Owner::History:storage::Owner::Sync);
    if (!lock.ok) return Read::Again;
    if (!c.day) {
        DIR *dir=opendir(root);
        if (!dir) return errno==ENOENT?Read::End:Read::Again;
        int best=0;
        while (auto *e=readdir(dir)) {
            if (strlen(e->d_name)!=8 || strspn(e->d_name,"0123456789")!=8) continue;
            int value=atoi(e->d_name);
            if (value>=oldest && value<=newest && value>0 && (!best || value<best)) best=value;
        }
        closedir(dir);
        if (!best) return Read::End;
        c.day=best;
    }
    char folder[96],path[200]{};
    snprintf(folder,sizeof folder,"%s/%08d",root,c.day);
    DIR *dir=opendir(folder);
    if (!dir) return Read::Again;
    unsigned at=0;
    while (auto *e=readdir(dir)) {
        const char *name=e->d_name;
        if (strlen(name)!=29 || name[16]!='-' || strcmp(name+25,".trk")) continue;
        if (at++==c.index) { snprintf(path,sizeof path,"%s/%.29s",folder,name); break; }
    }
    closedir(dir);
    if (!*path) {
        int best=0;
        dir=opendir(root);
        if (!dir) return Read::Again;
        while (auto *e=readdir(dir)) {
            if (strlen(e->d_name)!=8 || strspn(e->d_name,"0123456789")!=8) continue;
            int value=atoi(e->d_name);
            if (value>c.day && value<=newest && (!best || value<best)) best=value;
        }
        closedir(dir);
        if (!best) return Read::End;
        c={best,0};
        return Read::Skip;
    }
    FILE *f=fopen(path,"rb");
    if (!f) return Read::Again;
    auto &h=b.h;
    bool ok=fread(&h,sizeof h,1,f)==1 && h.magic==magic && h.count && h.count<=batch &&
        h.header_crc==header_crc(h);
    const bool skip=ok && filter && !filter(h);
    if (ok && !skip) ok=fread(b.rows,sizeof(Point),h.count,f)==h.count && h.crc==sum(b);
    bool retry=ferror(f);
    fclose(f);
    if (retry) return Read::Again;
    ++c.index;
    if (skip) return Read::Skip;
    if (!ok) { trace::Scope op({"track","store","trk_crc"}); op.result=ESP_ERR_INVALID_CRC; }
    return ok?Read::Ok:Read::Bad;
}
}
