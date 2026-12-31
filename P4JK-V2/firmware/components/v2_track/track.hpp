#pragma once
#include "v2_track.hpp"
#include "v2_storage.hpp"
#include "v2_trace.hpp"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include <atomic>
#include <cstring>
#include <cstdio>
namespace v2::track {
constexpr unsigned capacity=1024, batch=320, chunk=16;
constexpr char root[]=CONFIG_BSP_SD_MOUNT_POINT "/tracks";
constexpr char config[]=CONFIG_BSP_SD_MOUNT_POINT "/config/track.json";
struct Point {
    int64_t utc;
    uint32_t id,elapsed;
    int32_t lat,lon;
    float speed,course,alt,pressure;
    uint16_t valid;
    uint8_t sats,cut;
};
static_assert(sizeof(Point)<=48);
struct Header {
    uint32_t magic,count;
    uint64_t session;
    int64_t start;
    int32_t north,south,east,west;
    uint32_t first,crc,header_crc;
};
struct Block { Header h; Point rows[batch]; };
struct Config { char url[512],device[81],token[512]; };
struct Access {
    explicit Access(storage::Owner owner):ok(storage::claim_files(owner)) {}
    bool ok;
    ~Access(){ if(ok) storage::release_files(false); }
};
struct Cursor { int day{}; unsigned index{}; };
enum class Read { Ok, End, Again, Bad, Skip };
struct State {
    Point *points{};
    Point latest{};
    std::atomic<unsigned> in{},out{},lost{};
    uint64_t session;
    int64_t start;
    std::atomic<bool> parked{};
    Config credentials{};
    unsigned sent{},tail_n{};
    Point tail[chunk];
    int64_t follow{},contact{};
};
enum Flag : unsigned { Record=1, Upload=2, Show=4 };
extern std::atomic<unsigned> flags,days,color,width,checked,missing,repaired,revision;
extern std::atomic<bool> paused,manual_sync;
extern std::atomic<bool> reload,sync_now,interacting,online,configured,busy,failed,live,changed;
extern std::atomic<uint32_t> last;
extern std::atomic<bool> gap;
extern State *state;
inline int64_t ms(){return esp_timer_get_time()/1000;}
template<class T> T *alloc() {
    return static_cast<T *>(heap_caps_calloc(1,sizeof(T),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
}
int day(int64_t utc);
bool save(State &,unsigned count);
Read next(Cursor &,Block &,int oldest=0,int newest=99999999,bool (*filter)(const Header &)=nullptr);
bool latest_fix(Point &out);
void network(State &,bool ending);
void history(State &,bool ending);
void invalidate_history();
}
