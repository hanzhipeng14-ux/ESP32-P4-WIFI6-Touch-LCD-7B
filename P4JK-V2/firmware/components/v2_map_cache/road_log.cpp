#include "map_cache.hpp"
#include "v2_storage.hpp"
#include "v2_trace.hpp"
#include "esp_timer.h"
#include "sdkconfig.h"
#include <cstdio>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace v2::maps {
void Cache::record(road::Row row)
{
    unsigned i=pushed.load();
    bool full=i-drained.load()>=32;
    if (full) ++lost;
    row.lost=lost;
    row.version=1;
    row.checksum=road::sum(row);
    road::save(row);
    if (full || !records) return;
    records[i%32]=row;
    pushed=i+1;
}
void Cache::flush_log(bool final)
{
    unsigned begin=drained.load(), n=pushed.load()-begin;
    if (!n || (!final && (n<8 || touching || service!=2 || esp_timer_get_time()<retry_log))) return;
    retry_log=esp_timer_get_time()+5000000;
    trace::Scope op({"map","road","road_save"},parent);
    if (!storage::claim_files(storage::Owner::Road)) { op.result=ESP_ERR_INVALID_STATE; return; }
    constexpr auto path=CONFIG_BSP_SD_MOUNT_POINT "/P4ROAD1.BIN";
    // Each row is independently verifiable. Do not truncate an existing file.
    FILE *file=fopen(path,"r+b");
    if (!file && errno==ENOENT) {
        int fd=open(path,O_RDWR|O_CREAT|O_EXCL,0600);
        if (fd>=0) {
            file=fdopen(fd,"r+b");
            if (!file) close(fd);
        }
    }
    bool ok=false;
    if (file) {
        long size=fseek(file,0,SEEK_END)==0?ftell(file):-1;
        constexpr long cap=512*1024;
        if (size>=0 && size<=cap+4) {
            road::Row old{};
            bool valid=size==0 || (size>=64 && !fseek(file,0,SEEK_SET) &&
                fread(&old,sizeof old,1,file)==1 && old.version==1 && old.checksum==road::sum(old));
            long pos=size-size%64;
            if (valid && size>=cap) {
                uint32_t cursor=0;
                if (size==cap+4 && !fseek(file,cap,SEEK_SET) && fread(&cursor,4,1,file)==1 &&
                    cursor<cap && !(cursor%64)) pos=cursor;
                else pos=0;
            }
            ok=valid && !fseek(file,pos,SEEK_SET);
            unsigned left=n;
            while (ok && left) {
                unsigned offset=(begin+n-left)%32;
                unsigned take=left<32-offset?left:32-offset;
                if (pos+long(take)*64>cap) take=(cap-pos)/64;
                ok=fwrite(records+offset,sizeof(road::Row),take,file)==take;
                left-=take;
                pos+=take*64;
                if (pos==cap) { pos=0; if (left && fseek(file,0,SEEK_SET)) ok=false; }
            }
            if (ok && (size>=cap || pos<long(n*64))) {
                uint32_t cursor=pos;
                ok=!fseek(file,cap,SEEK_SET) && fwrite(&cursor,4,1,file)==1;
            }
        }
        if (fclose(file)) ok=false;
    }
    storage::release_files(false);
    if (ok) drained=begin+n;
    else op.result=ESP_FAIL;
}
}
