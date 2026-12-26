#include <cerrno>
#ifdef _WIN32
#include <io.h>
#include "desktop.inc"
#else
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_sntp.h"
#include "esp_wifi.h"
#include "esp_heap_caps.h"
#include "esp_spiffs.h"
#include "esp_vfs_fat.h"
#include "esp_jpeg_dec.h"
#include "board_storage.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include "png.h"
#include "cJSON.h"
#include "nvs.h"
#include <ctime>
#include <cmath>
#include <string>
#include "systems/base/esp_brookesia_diag.hpp"
#include "freertos/idf_additions.h"

extern "C" bool p4_card_take(void);
extern "C" void p4_card_release(void);
extern "C" volatile int64_t p4CardIoAt;   // TF 服务最近一次读写时刻(ms)
extern "C" volatile uint8_t p4CardIoWrite; // 1=写，0=读
// 状态栏 TF 读写指示灯：每次卡操作结束记录类型与时刻，显示端据此判断读/写/空闲。
static std::atomic<int64_t> cardReadAt{},cardWriteAt{};
struct CardAccess {
    bool held,write;
    // 双通道下另一线程可能正在读写 SD 卡：短暂等待释放，避免直接当缓存未命中。
    explicit CardAccess(unsigned waitMs=0,bool write=false):write(write){
        held=p4_card_take();
        for(unsigned waited=0;!held&&waited<waitMs;waited+=10){
            vTaskDelay(pdMS_TO_TICKS(10));held=p4_card_take();
        }
        if(held)(write?cardWriteAt:cardReadAt).store(esp_timer_get_time()/1000);
    }
    ~CardAccess(){
        if(held){
            (write?cardWriteAt:cardReadAt).store(esp_timer_get_time()/1000);
            p4_card_release();
        }
    }
};
#endif
namespace cruise {
using diagnostics::Fix;
static int64_t now(){return esp_timer_get_time()/1000;}
// 地图阶段耗时统计：高频阶段只累计，每 5 秒由 tick 汇总输出一次（模拟器下不输出）。
#ifdef _WIN32
struct CruiseAgg {
    CruiseAgg(const char *,const char * =nullptr,int =-1){}
    void add(int64_t){}
    void report(){}
};
#else
using CruiseAgg=esp_brookesia::diag::StageAgg;
#endif
struct CruiseTimed {
    CruiseAgg &agg;int64_t start;
    explicit CruiseTimed(CruiseAgg &a):agg(a),start(esp_timer_get_time()){}
    ~CruiseTimed(){agg.add(esp_timer_get_time()-start);}
    CruiseTimed(const CruiseTimed &)=delete;
    CruiseTimed &operator=(const CruiseTimed &)=delete;
};
static CruiseAgg aggFetch("cruise.fetch","Cruise"),aggHttp("cruise.fetch.http","Cruise"),
    aggDecode("cruise.fetch.decode","Cruise"),aggDiskRead("cruise.cache.read","Cruise"),
    aggDiskWrite("cruise.cache.write","Cruise"),aggIo("cruise.io.job","Cruise"),
    aggQueue("cruise.io.queue","Cruise"),aggUpload("cruise.upload","Cruise"),
    aggRender("cruise.render","Cruise"),aggTick("cruise.tick","Cruise");
static void reportCruiseDiag(){
    aggFetch.report();aggHttp.report();aggDecode.report();aggDiskRead.report();
    aggDiskWrite.report();aggIo.report();aggQueue.report();aggUpload.report();
    aggRender.report();aggTick.report();
#ifndef _WIN32
    size_t flashTotal=0,flashUsed=0;
    bool flashOk=esp_spiffs_info("storage",&flashTotal,&flashUsed)==ESP_OK&&flashUsed<=flashTotal;
    printf("[P4-DIAG][mem] src=cruise dma_free=%u dma_largest=%u flash_free=%u flash_total=%u flash_ok=%d\n",
        unsigned(heap_caps_get_free_size(MALLOC_CAP_DMA)),
        unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_DMA)),
        flashOk?unsigned(flashTotal-flashUsed):0u,flashOk?unsigned(flashTotal):0u,int(flashOk));
#endif
}
#ifndef _WIN32
static void (*closeRequest)();
static bool exitRequested;
#endif
struct Config {
    bool on[8]={false,true,true,true,false,false,false,false};
    int style{};
    double lat{},lon{};
    char key[65]{},url[192]{},token[160]{},device[49]{};
};
static Config cfg;
struct Options {
    bool cache=false,names=true,alerts=true;
    int interval=3,stopped=30,sensitivity=1;
};
static Options options;
#ifdef _WIN32
int appendBarometer(const Fix &fix){
    (void)fix;
    return 6;
}
#else
static bool writeAll(int fd,const char *data,size_t size){
    while(size){
        ssize_t written=write(fd,data,size);
        if(written<0&&errno==EINTR)continue;
        if(written<=0)return false;
        data+=written;size-=size_t(written);
    }
    return true;
}
int appendBarometer(const diagnostics::BarometerSample &sample,const Fix &fix){
    CardAccess access(0,true);
    if(!access.held)return 2;
    if(board_sdcard_mount()!=ESP_OK)return 3;
    if(mkdir("/sdcard/p4jk",0775)&&errno!=EEXIST)return 3;
    static constexpr char header[]=
        "utc_epoch,uptime_ms,latitude,longitude,speed_kmh,accuracy_m,pressure_hpa,temperature_c,"
        "raw_pressure,raw_temperature,altitude_m,relative_altitude_m,vertical_speed_mpm,grade_percent,"
        "p0_hpa,p0_calibrated,gnss_altitude_m\n";
    char line[256];
    bool hasFix=fix.stamp&&esp_timer_get_time()-fix.stamp<diagnostics::gpsFreshUs()&&
        std::isfinite(fix.lat)&&std::isfinite(fix.lon);
    int length=hasFix?
        snprintf(line,sizeof(line),"%lld,%lld,%.7f,%.7f,%.2f,%.1f,%.2f,%.2f,%u,%u,%.2f,%.2f,%.2f,",
            (long long)sample.utcEpoch,(long long)sample.uptimeMs,fix.lat,fix.lon,fix.speed,fix.accuracy,
            sample.pressure,sample.temperature,unsigned(sample.rawPressure),unsigned(sample.rawTemperature),
            sample.altitude,sample.relativeAltitude,sample.verticalSpeed):
        snprintf(line,sizeof(line),"%lld,%lld,,,,,%.2f,%.2f,%u,%u,%.2f,%.2f,%.2f,",
            (long long)sample.utcEpoch,(long long)sample.uptimeMs,sample.pressure,sample.temperature,
            unsigned(sample.rawPressure),unsigned(sample.rawTemperature),sample.altitude,
            sample.relativeAltitude,sample.verticalSpeed);
    if(length<0||size_t(length)>=sizeof(line))return 5;
    int tail=sample.hasGrade&&hasFix?
        snprintf(line+length,sizeof(line)-size_t(length),"%.2f,%.2f,%u,",
            sample.grade,sample.referencePressure,sample.referenceCalibrated?1u:0u):
        snprintf(line+length,sizeof(line)-size_t(length),",%.2f,%u,",
            sample.referencePressure,sample.referenceCalibrated?1u:0u);
    if(tail<0||size_t(length+tail)>=sizeof(line))return 5;
    int altitudeTail=sample.hasGnssAltitude?
        snprintf(line+length+tail,sizeof(line)-size_t(length+tail),"%.2f\n",sample.gnssAltitude):
        snprintf(line+length+tail,sizeof(line)-size_t(length+tail),"\n");
    if(altitudeTail<0||size_t(length+tail+altitudeTail)>=sizeof(line))return 5;

    char prefix[24];
    if(sample.utcEpoch>=1700000000){
        time_t epoch=static_cast<time_t>(sample.utcEpoch);
        struct tm utc{};
        if(gmtime_r(&epoch,&utc)){
            unsigned year=unsigned(utc.tm_year+1900),month=unsigned(utc.tm_mon+1);
            if(year>=1000&&year<=9999&&month>=1&&month<=12){
                memcpy(prefix,"barometer-v2-",13);
                prefix[13]=char('0'+year/1000);
                prefix[14]=char('0'+year/100%10);
                prefix[15]=char('0'+year/10%10);
                prefix[16]=char('0'+year%10);
                prefix[17]=char('0'+month/10);
                prefix[18]=char('0'+month%10);
                prefix[19]=0;
            }else strcpy(prefix,"barometer-v2-unsynced");
        }else strcpy(prefix,"barometer-v2-unsynced");
    }else strcpy(prefix,"barometer-v2-unsynced");

    static char activePrefix[24]{};
    static unsigned activeSegment=0;
    static constexpr off_t segmentLimit=8*1024*1024;
    static constexpr unsigned maxSegments=9999;
    if(strcmp(prefix,activePrefix)){
        snprintf(activePrefix,sizeof(activePrefix),"%s",prefix);
        activeSegment=1;
        for(;;){
            if(activeSegment>maxSegments)return 4;
            char path[64];
            snprintf(path,sizeof(path),"/sdcard/p4jk/%s-%04u.csv",activePrefix,activeSegment);
            struct stat candidateStat{};
            if(stat(path,&candidateStat)==0){
                if(candidateStat.st_size<segmentLimit)break;
                ++activeSegment;
                continue;
            }
            if(errno==ENOENT)break;
            return 4;
        }
    }

    char path[64];
    snprintf(path,sizeof(path),"/sdcard/p4jk/%s-%04u.csv",activePrefix,activeSegment);
    struct stat st{};
    bool missing=stat(path,&st)!=0;
    if(missing&&errno!=ENOENT)return 4;
    if(!missing&&st.st_size>=segmentLimit){
        if(activeSegment>=maxSegments)return 4;
        ++activeSegment;
        snprintf(path,sizeof(path),"/sdcard/p4jk/%s-%04u.csv",activePrefix,activeSegment);
        missing=stat(path,&st)!=0;
        if(missing&&errno!=ENOENT)return 4;
    }
    int fd=open(path,O_WRONLY|O_CREAT|O_APPEND,0666);
    if(fd<0)return 4;
    bool ok=true;
    if(missing||st.st_size==0)ok=writeAll(fd,header,sizeof(header)-1);
    if(ok)ok=writeAll(fd,line,size_t(length+tail+altitudeTail));
    bool closed=close(fd)==0;
    return ok&&closed?1:5;
}
#endif
static bool checkTileUpdates=false;
static std::atomic<bool> caching{};
static std::atomic<unsigned> readErrors{},writeErrors{},villageErrors{},hits{},writes{};

#ifdef _WIN32
static bool put(const char *k,const void *data,size_t n){return desktop::store(k,data,n);}
static bool get(const char *k,void *data,size_t n){return desktop::read(k,data,n);}
#else
static nvs_handle_t nv;
static bool put(const char *k,const void *data,size_t n){
    return nv&&nvs_set_blob(nv,k,data,n)==ESP_OK&&nvs_commit(nv)==ESP_OK;
}
static bool get(const char *k,void *data,size_t n){
    size_t len=n;
    return nv&&nvs_get_blob(nv,k,data,&len)==ESP_OK&&len==n;
}
#endif
static const char *notice="";
static bool saveOptions(){
    bool ok=put("options",&options,sizeof options);
    notice=ok?"已保存":"保存失败";
    return ok;
}
static bool save(){
    bool ok=put("settings",&cfg,sizeof cfg);
    notice=ok?"已保存":"保存失败";
    return ok;
}
struct Point {int32_t lat,lon;uint32_t ts;};
struct Block {uint32_t seq;Point p[16];};
static constexpr unsigned blocks=512,capacity=blocks*16;
static Block *history;
struct Projection {int32_t x,y;};
static Projection *projected;
static Projection project(Point p){
    double y=asinh(tan(std::clamp(p.lat/1e7,-85.,85.)*3.141592653589793/180))/3.141592653589793;
    return {(int32_t)lround((p.lon/1e7+180)/360*67108864.),(int32_t)lround((1-y)*33554432.)};
}
static unsigned count;
static bool dirty,writeFault;
static int64_t dirtySince;
struct Sampling {
    bool stopped=false,started=false,havePrevious=false;
    int64_t lastWrite=-1,previousTime=0,intenseUntil=0,slowSince=-1;
    double previousSpeed=0,previousCourse=-1,lastCourse=-1;
    static double turn(double a,double b){
        if(a<0||b<0)return 0;
        auto d=fabs(a-b);return std::min(d,360.-d);
    }
    bool due(int64_t t,double speed,double course){
        if(speed<0){havePrevious=false;slowSince=-1;return false;}
        if(speed<1){
            if(slowSince<0)slowSince=t;
            if(stopped||t-slowSince<2000)return false;
            stopped=true;havePrevious=false;lastWrite=t;
            return true;
        }
        slowSince=-1;
        if(speed<3)return false;
        bool depart=stopped||!started;
        stopped=false;started=true;
        auto dt=t-previousTime;
        if(havePrevious&&dt>0&&dt<=3500){
            double accel=fabs(speed-previousSpeed)*1000./(3.6*dt);
            if(accel>=2.5||turn(course,previousCourse)>=10||turn(course,lastCourse)>=15)
                intenseUntil=t+3000;
        }
        previousTime=t;previousSpeed=speed;previousCourse=course;havePrevious=true;
        int interval=t<intenseUntil?1000:speed>=80?5000:3000;
        if(!depart&&lastWrite>=0&&t-lastWrite<interval)return false;
        lastWrite=t;lastCourse=course;
        return true;
    }
};
static Sampling sampling;
static void flushTrack(){
    if(!dirty||!history||!count)return;
    unsigned i=((count-1)/16)%blocks;
    char k[12];snprintf(k,sizeof(k),"track%u",i);
    auto &b=history[i];b.seq=count;
    writeFault=!put(k,&b,sizeof b);
    if(!writeFault){dirty=false;dirtySince=0;}
    else notice="轨迹保存失败";
}
static void load(){
    static bool loaded;
    if(loaded)return;
#ifdef _WIN32
    history=(Block*)calloc(blocks,sizeof(Block));
    if(!history){notice="轨迹内存不足";return;}
#else
    if(nvs_open("cruise",NVS_READWRITE,&nv)!=ESP_OK){notice="存储不可用";return;}
    history=(Block*)heap_caps_calloc(blocks,sizeof(Block),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!history){nvs_close(nv);nv=0;notice="轨迹内存不足";return;}
#endif
    projected=(Projection*)heap_caps_malloc(capacity*sizeof(Projection),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    loaded=true;
    Config tmp;
    if(get("settings",&tmp,sizeof tmp)&&tmp.style>=0&&tmp.style<3)cfg=tmp;
    Options loadedOptions=options;
    get("options",&loadedOptions,sizeof loadedOptions);
    get("tileUpdates",&checkTileUpdates,sizeof checkTileUpdates);
    if(loadedOptions.interval==15)loadedOptions.interval=3;
    if(loadedOptions.stopped==300)loadedOptions.stopped=30;
#ifndef _WIN32
    portENTER_CRITICAL(&diagnostics::guard);
#endif
    options=loadedOptions;
#ifndef _WIN32
    portEXIT_CRITICAL(&diagnostics::guard);
#endif
    for(unsigned i=0;i<blocks;i++){
        char k[12];snprintf(k,sizeof k,"track%u",i);
        if(get(k,&history[i],sizeof(Block))&&history[i].seq&&((history[i].seq-1)/16)%blocks==i)
            count=std::max<unsigned>(count,history[i].seq);
    }
    if(projected)for(unsigned i=0;i<std::min(count,capacity);i++)projected[i]=project(history[i/16].p[i%16]);
}
static double world(int z){return 256.*(1<<z);}
static double px(double lon,int z){return (lon+180)/360*world(z);}
static double py(double lat,int z){return (1-asinh(tan(std::clamp(lat,-85.,85.)*3.141592653589793/180))/3.141592653589793)*.5*world(z);}
struct Tile {int x,y,z,style;uint16_t *pixels;};
struct Period {unsigned days=3,first=0,last=0;};
static Period period;
static unsigned chinaDay(){return unsigned((time(nullptr)+28800)/86400);}
static unsigned firstDay(){return period.days?chinaDay()+1-period.days:period.first;}
static unsigned lastDay(){return period.days?chinaDay():period.last;}
static std::string dayText(unsigned day){
    time_t t=time_t(day)*86400;
    char b[16]{};
    struct tm value{};
#ifdef _WIN32
    gmtime_s(&value,&t);
#else
    gmtime_r(&t,&value);
#endif
    strftime(b,sizeof b,"%Y-%m-%d",&value);
    return b;
}
static unsigned parseDay(const char *s){
    if(strlen(s)!=8||strspn(s,"0123456789")!=8)return 0;
    unsigned v=unsigned(strtoul(s,nullptr,10)),y=v/10000,m=v/100%100,d=v%100;
    if(y<2020||y>2099||m<1||m>12||!d||d>31)return 0;
    unsigned lo=18000,hi=48000;
    std::string key=std::string(s,4)+"-"+std::string(s+4,2)+"-"+(s+6);
    while(lo<hi){unsigned mid=(lo+hi)/2;if(dayText(mid)<key)lo=mid+1;else hi=mid;}
    return dayText(lo)==key?lo:0;
}
struct Page {Point points[1000];unsigned size;long long cursor,snapshot;bool more;};
static Point *cloud=nullptr;
static unsigned cloudCount,cloudLimit,rangeStart,rangeEnd;
static long long cursor,snapshot;
static int64_t syncAt;
static int64_t backupAt;
static void resetRange(){
    rangeStart=firstDay();rangeEnd=lastDay();cloudCount=0;cursor=snapshot=syncAt=0;
}
struct Job {
    int kind;
    unsigned char lane{};
    Page *page;
    unsigned first,last;
    Tile tile;
    Config settings;
    Options opts;
    bool online;
    bool labelsOnly{},baseOnly{},diskOnly{},complete{},refresh{},cacheSave{};
    uint32_t checked{},priorChecksum{};
    int64_t writeMicros{};
    int64_t queuedAt{};
    unsigned parkingEpoch{};
    long long fixTimeMs{};
    uint32_t day;
    bool attempt[2],success[2],skipNames;
    bool follow{},followKnown{};
    bool ringAck{},spoolInit{},spoolCompact{};
    long long ackTrip{},diskTrip{};
    uint32_t ackId{},diskId{},spoolCount{},spoolWritten{};
    unsigned spoolLoaded{};
    Fix fix;
    char result[100];
};
static constexpr unsigned kTileLanes=2;
#ifdef _WIN32
static std::future<Job> pending;
static bool jobs=true;
#else
static QueueHandle_t jobs[kTileLanes],done;
static unsigned mapLanes; // 实际启动成功的瓦片通道数

#endif
static std::atomic<bool> reporting{},villages{};
static std::atomic<bool> followTrack{};
// 轨迹点不丢失：采样点先进入 PSRAM 待传环（按时间顺序），再成段落盘到 TF 的持久轨迹池；
// 上传得到服务端确认后才从环中释放，全部确认后清空池文件。断网或重启后从 TF 池恢复未确认点继续补传，
// 服务端按 device+dataset+id 去重，重发安全。网页未追踪时行驶上报放宽到 60 秒，积压点多批（每批最多 10 点）补传，
// 网页追踪时沿用快报间隔。
static constexpr unsigned reportRingCap=8192; // 约 320KB PSRAM，按 3 秒采样约可缓存 6.8 小时
static constexpr unsigned spoolBatch=256;     // 单次落盘上限（Page 缓冲可容纳）
static constexpr int16_t reportAltitudeUnknown=-32768;
struct ReportPoint {
    uint32_t check,id;              // check: 整条记录的校验；id: 数据集内递增序号
    int32_t lat,lon;                // 1e-7 度
    uint32_t ts;                    // UTC 秒
    uint32_t tripLo,tripHi;         // 数据集标识（会话起始毫秒时间）
    int16_t accuracy,speed,course;  // 精度×100、速度(km/h)×100、方向×100，负数表示未知
    int16_t altitude;               // 气压海拔（米，P0 经 GPS 校准），reportAltitudeUnknown 表示未知
    uint16_t flags;                 // bit0: 数据集首点（segment_start）
    uint16_t reserved;              // 显式保留，保证结构体无隐式填充且正好 40 字节
};
static_assert(sizeof(ReportPoint)==40,"ReportPoint layout");
// v1（36 字节）旧池记录，只用于迁移读取。
struct LegacyReportPoint {
    uint32_t check,id;
    int32_t lat,lon;
    uint32_t ts,tripLo,tripHi;
    int16_t accuracy,speed,course;
    uint16_t flags;
};
static_assert(sizeof(LegacyReportPoint)==36,"LegacyReportPoint layout");
static uint32_t reportCheckBytes(const void *data,size_t size){
    auto p=(const uint8_t*)data;uint32_t h=2166136261u;
    for(size_t i=4;i<size;i++)h=(h^p[i])*16777619u;
    return h;
}
static uint32_t reportCheck(const ReportPoint &r){return reportCheckBytes(&r,sizeof r);}
static ReportPoint fromLegacy(const LegacyReportPoint &l){
    ReportPoint r{};
    r.id=l.id;r.lat=l.lat;r.lon=l.lon;r.ts=l.ts;r.tripLo=l.tripLo;r.tripHi=l.tripHi;
    r.accuracy=l.accuracy;r.speed=l.speed;r.course=l.course;r.flags=l.flags;
    r.altitude=reportAltitudeUnknown;
    r.check=reportCheck(r);
    return r;
}
static long long reportTrip(const ReportPoint &r){
    return (long long)((uint64_t(r.tripHi)<<32)|uint64_t(r.tripLo));
}
static bool reportAfter(long long trip,uint32_t id,long long atrip,uint32_t aid){
    return trip>atrip||(trip==atrip&&id>aid);
}
struct ReportRingData {ReportPoint *items{};unsigned head{},n{};};
static ReportRingData reportRing;
static std::atomic<unsigned> reportDropped{};
static std::atomic<int64_t> reportLastAt{};
#ifdef _WIN32
static void reportLock(){}
static void reportUnlock(){}
#else
static portMUX_TYPE reportMux=portMUX_INITIALIZER_UNLOCKED;
static void reportLock(){portENTER_CRITICAL(&reportMux);}
static void reportUnlock(){portEXIT_CRITICAL(&reportMux);}
#endif
static bool reportAlloc(){
    if(reportRing.items)return true;
#ifdef _WIN32
    reportRing.items=(ReportPoint*)malloc(reportRingCap*sizeof(ReportPoint));
#else
    reportRing.items=(ReportPoint*)heap_caps_aligned_alloc(16,reportRingCap*sizeof(ReportPoint),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#endif
    return reportRing.items!=nullptr;
}
// 未开启网页追踪时，只有待传点积压到这个数量才连续快报；否则按 60 秒节奏批量上报。
static constexpr unsigned reportFastBacklog=20;
static unsigned reportCount(){
    reportLock();unsigned count=reportRing.n;reportUnlock();
    return count;
}
static unsigned reportFront(ReportPoint *out,unsigned cap){
    reportLock();
    unsigned take=0;
    if(reportRing.n){
        long long trip=reportTrip(reportRing.items[reportRing.head]);
        while(take<cap&&take<reportRing.n){
            auto &r=reportRing.items[(reportRing.head+take)%reportRingCap];
            if(reportTrip(r)!=trip)break;
            out[take++]=r;
        }
    }
    reportUnlock();
    return take;
}
// 取环尾部尚未落盘且尚未确认的记录（out 为空时只返回数量）。
static unsigned reportUnpersisted(ReportPoint *out,unsigned cap,long long diskTrip,uint32_t diskId,long long ackTrip,uint32_t ackId){
    reportLock();
    long long cursorTrip=diskTrip;uint32_t cursorId=diskId;
    if(reportAfter(ackTrip,ackId,cursorTrip,cursorId)){cursorTrip=ackTrip;cursorId=ackId;}
    unsigned start=0;
    for(;start<reportRing.n;start++){
        auto &r=reportRing.items[(reportRing.head+start)%reportRingCap];
        if(reportAfter(reportTrip(r),r.id,cursorTrip,cursorId))break;
    }
    unsigned avail=reportRing.n-start,take=out?std::min(avail,cap):avail;
    if(out)for(unsigned i=0;i<take;i++)out[i]=reportRing.items[(reportRing.head+start+i)%reportRingCap];
    reportUnlock();
    return take;
}
static long long reportTripBase;
static uint32_t reportNextId;
static bool altitudeOk;
static double altitudeM;
static void reportSample(const Fix &f,long long ms){
    if(!reporting||f.accuracy<0||f.accuracy>50)return;
    if(!reportAlloc())return;
    ReportPoint r{};
    r.lat=(int32_t)lround(f.lat*1e7);r.lon=(int32_t)lround(f.lon*1e7);
    r.ts=(uint32_t)(ms/1000);
    r.accuracy=(int16_t)lround(f.accuracy*100);
    r.speed=f.speed>=0&&f.speed<=320?(int16_t)lround(f.speed*100):-1;
    r.course=f.course>=0&&f.course<359.995?(int16_t)lround(f.course*100):-1;
    r.altitude=altitudeOk&&std::isfinite(altitudeM)&&altitudeM>=-1000&&altitudeM<=9000?
        int16_t(lround(altitudeM)):reportAltitudeUnknown;
    reportLock();
    if(!reportTripBase)reportTripBase=(long long)time(nullptr)*1000;
    r.id=++reportNextId;
    uint64_t trip=uint64_t(reportTripBase);
    r.tripLo=uint32_t(trip);r.tripHi=uint32_t(trip>>32);
    r.flags=r.id==1?1:0;
    r.check=reportCheck(r);
    if(reportRing.n==reportRingCap){reportRing.head=(reportRing.head+1)%reportRingCap;reportRing.n--;reportDropped++;}
    reportRing.items[(reportRing.head+reportRing.n++)%reportRingCap]=r;
    reportUnlock();
    reportLastAt.store(now());
}
// 切换上报服务/设备/令牌时清空待传环并重新开始一个数据集。
static void reportReset(){
    reportLock();reportRing.head=reportRing.n=0;reportTripBase=0;reportNextId=0;reportUnlock();
}
// TF 持久轨迹池（/sdcard/P4TRACK.BIN）：固定 12 字节头 + 连续 ReportPoint 记录。
// v2 记录 40 字节（含气压海拔），读取时兼容 v1（36 字节）并在 archive 中迁移。
// 上传确认游标存 NVS "spoolAck"，文件末尾由 spoolEnd 记录，写入恢复时截掉半截尾记录。
static constexpr uint16_t spoolVersion=2;
struct SpoolHeader {uint32_t magic;uint16_t version,recSize;uint32_t reserved;};
static_assert(sizeof(SpoolHeader)==12,"SpoolHeader layout");
struct SpoolAck {uint32_t magic;long long trip;uint32_t id;};
static constexpr uint32_t spoolMagic=0x50345331u,spoolAckMagic=0x504b4131u;
static std::atomic<uint32_t> spoolEnd{};   // 当前池文件有效末尾字节位置（含头部）
static std::atomic<bool> spoolReset{};
static std::atomic<long long> diskTrip;
static std::atomic<uint32_t> diskId;
static int64_t spoolAt;
static std::atomic<long long> spoolAckTrip;
static std::atomic<uint32_t> spoolAckId;
static std::atomic<bool> spoolInitDone;
static bool spoolTruncate(FILE *fp,uint32_t size){
#ifdef _WIN32
    return _chsize_s(_fileno(fp),(long)size)==0;
#else
    return ftruncate(fileno(fp),(off_t)size)==0;
#endif
}

// 服务端已确认到 (trip,id)：把环里不晚于它的记录弹掉。
static void reportAckPop(long long trip,uint32_t id){
    reportLock();
    while(reportRing.n){
        auto &r=reportRing.items[reportRing.head];
        if(reportAfter(trip,id,reportTrip(r),r.id)){reportRing.head=(reportRing.head+1)%reportRingCap;reportRing.n--;}
        else break;
    }
    reportUnlock();
}
// 只读回放：TF 池里确认游标之后的记录，按同一个数据集取一批（最多 cap 条）。
static unsigned spoolReadAfter(ReportPoint *out,unsigned cap){
#ifndef _WIN32
    CardAccess lock(0,false);
    if(!lock.held||board_sdcard_mount()!=ESP_OK)return 0;
    FILE *fp=fopen("/sdcard/P4TRACK.BIN","rb");
    if(!fp)return 0;
    unsigned take=0;long long trip=0;long long ackT=spoolAckTrip.load();uint32_t ackI=spoolAckId.load();
    SpoolHeader h{};
    if(fread(&h,sizeof h,1,fp)==1&&h.magic==spoolMagic){
        if(h.version==spoolVersion&&h.recSize==sizeof(ReportPoint)){
            ReportPoint r{};
            while(fread(&r,sizeof r,1,fp)==1){
                if(r.check!=reportCheck(r))break;
                if(!reportAfter(reportTrip(r),r.id,ackT,ackI))continue;
                if(!take)trip=reportTrip(r);
                else if(reportTrip(r)!=trip)break;
                out[take++]=r;
                if(take==cap)break;
            }
        }else if(h.version==1&&h.recSize==sizeof(LegacyReportPoint)){
            LegacyReportPoint l{};
            while(fread(&l,sizeof l,1,fp)==1){
                if(l.check!=reportCheckBytes(&l,sizeof l))break;
                ReportPoint r=fromLegacy(l);
                if(!reportAfter(reportTrip(r),r.id,ackT,ackI))continue;
                if(!take)trip=reportTrip(r);
                else if(reportTrip(r)!=trip)break;
                out[take++]=r;
                if(take==cap)break;
            }
        }
    }
    fclose(fp);
    return take;
#else
    (void)out;(void)cap;return 0;
#endif
}
#ifdef _WIN32
static void *ram(size_t bytes){return malloc(bytes);}
using desktop::decode;
static int request(const char *url,uint8_t *buf,int cap,const char *body=nullptr,const char *token=nullptr,unsigned lane=0){
    (void)body;(void)token;(void)lane;
    return desktop::download(url,buf,cap);
}
#else
// 双通道瓦片下载：每个通道各保留一条 HTTPS 连接，空闲 3 秒、内存不足或上报让路时
// 由该通道自己的 worker 关闭并清理，归还 TLS/TCP 缓冲。
// 0 normal, 1 uploader requests yield, 2 every map channel closed its retained connection.
static std::atomic<int> reportPause{};
static std::atomic<int> laneAckGoal{1};
// 工程未开启 MBEDTLS_THREADING_C：首条瓦片 HTTPS 握手初始化证书包时串行执行，
// 避免两条通道同时首次 attach 造成全局静态状态竞态；之后各通道用各自独立 TLS 上下文。
static std::atomic<bool> crtReady{},crtBusy{};
static std::atomic<bool> tileLaneClosed[kTileLanes];
static esp_http_client_handle_t tileConnection[kTileLanes];
static int64_t tileResponseAt[kTileLanes];
static void closeTileConnection(unsigned lane){
    if(lane>=kTileLanes)return;
    if(tileConnection[lane]){esp_http_client_close(tileConnection[lane]);esp_http_client_cleanup(tileConnection[lane]);}
    tileConnection[lane]=nullptr;tileResponseAt[lane]=0;
}
static bool tileMemoryReady(){
    // sdio_read 需要一次 11776 字节连续 DMA 块；两条通道并行时保留更多余量，
    // 内存紧张时 serviceTileConnection() 主动关闭连接归还缓冲，避免触发 SDIO 断言重启。
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)>=64*1024&&
           heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)>=32*1024&&
           heap_caps_get_free_size(MALLOC_CAP_DMA)>=48*1024&&
           heap_caps_get_largest_free_block(MALLOC_CAP_DMA)>=32*1024;
}
static void serviceTileConnection(unsigned lane){
    if(lane>=kTileLanes)return;
    if(reportPause.load()==1){
        if(!tileLaneClosed[lane].exchange(true)){
            closeTileConnection(lane);
            int closed=0;
            for(unsigned i=0;i<kTileLanes;i++)if(tileLaneClosed[i].load())closed++;
            if(closed>=laneAckGoal.load())reportPause=2;
        }
    }else if(tileConnection[lane]&&(now()-tileResponseAt[lane]>=3000||!tileMemoryReady())){
        closeTileConnection(lane);
    }
}
struct ReportTurn {
    bool ready=false;
    ReportTurn(){
        for(auto &f:tileLaneClosed)f=false;
        laneAckGoal=int(mapLanes?mapLanes:1);
        reportPause=1;auto deadline=now()+8000;
        while(reportPause.load()!=2&&now()<deadline)vTaskDelay(pdMS_TO_TICKS(25));
        ready=reportPause.load()==2;
    }
    ~ReportTurn(){reportPause=0;for(auto &f:tileLaneClosed)f=false;}
};
static int request(const char *url,uint8_t *buf,int cap,const char *body=nullptr,const char *token=nullptr,unsigned lane=0){
    if(lane>=kTileLanes)lane=0;
    if(!body)while(reportPause.load()!=0){
        serviceTileConnection(lane);vTaskDelay(pdMS_TO_TICKS(25));
    }
    bool tile=!body&&!strncmp(url,"https://t0.tianditu.gov.cn/",strlen("https://t0.tianditu.gov.cn/"));
    if(tile)serviceTileConnection(lane);
    esp_http_client_config_t opt{};
    opt.url=url;opt.timeout_ms=4500;opt.crt_bundle_attach=esp_crt_bundle_attach;
    opt.disable_auto_redirect=true;
    auto h=tile&&tileConnection[lane]?tileConnection[lane]:esp_http_client_init(&opt);
    if(!h){
        if(body)printf("[P4-REPORT] stage=client_init internal=%u largest=%u DMA=%u\n",
            unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),
            unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),
            unsigned(heap_caps_get_free_size(MALLOC_CAP_DMA)));
        return 0;
    }
    if(tile&&h==tileConnection[lane]&&esp_http_client_set_url(h,url)!=ESP_OK){closeTileConnection(lane);return 0;}
    int size=0;
    if(body){
        esp_http_client_set_method(h,HTTP_METHOD_POST);
        esp_http_client_set_header(h,"Content-Type","application/json");
        std::string auth="Bearer ";auth+=token;
        esp_http_client_set_header(h,"Authorization",auth.c_str());
    }
    int len=body?strlen(body):0;
    const char *stage="connect";
    bool reused=tile&&h==tileConnection[lane];
    int64_t started=now();
    esp_err_t openRc=ESP_FAIL;
    int writeRc=-1;
    int64_t headersRc=-1;
    // 首次瓦片握手串行化：仅一条通道先进入握手完成证书包初始化，其余通道等待其结束。
    bool tileInitOwner=false;
    if(tile&&!crtReady.load()){
        if(!crtBusy.exchange(true))tileInitOwner=true;
        else{
            auto deadline=now()+6000;
            while(!crtReady.load()&&now()<deadline)vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if((openRc=esp_http_client_open(h,len))==ESP_OK){
        stage="send";
        if(!len||(writeRc=esp_http_client_write(h,body,len))==len){
            stage="headers";
            if((headersRc=esp_http_client_fetch_headers(h))>=0&&esp_http_client_get_status_code(h)==200){
                stage="response";size=esp_http_client_read_response(h,(char*)buf,cap);
                if(size<0||!esp_http_client_is_complete_data_received(h))size=0;
            }
        }
    }
    if(tileInitOwner){crtBusy=false;crtReady=true;}
    int status=esp_http_client_get_status_code(h);
    if(tile&&(size<=0||status!=200)){
        // 瓦片失败时才输出：失败阶段、耗时、各阶段返回值和 TLS 错误，用于区分卡在 TCP 还是握手。
        int tlsErr=0,tlsFlags=0;
        esp_http_client_get_and_clear_last_tls_error(h,&tlsErr,&tlsFlags);
        printf("[P4-MAP] tile failed stage=%s lane=%u ms=%lld open=%d write=%d headers=%lld http=%d errno=%d tls=%d tls_flags=%d reused=%d mem_ok=%d\n",
            stage,lane,static_cast<long long>(now()-started),static_cast<int>(openRc),writeRc,
            static_cast<long long>(headersRc),status,
            esp_http_client_get_errno(h),tlsErr,tlsFlags,reused?1:0,tileMemoryReady()?1:0);
    }
    if(body&&(!size||status!=200))printf("[P4-REPORT] stage=%s HTTP=%d bytes=%d internal=%u largest=%u DMA=%u DMA-largest=%u\n",
        stage,status,size,unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),
        unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),
        unsigned(heap_caps_get_free_size(MALLOC_CAP_DMA)),unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_DMA)));
    if(!body&&status>0&&status!=200)size=-status;
    if(tile&&size>0&&status==200&&tileMemoryReady()&&reportPause.load()==0){
        tileConnection[lane]=h;tileResponseAt[lane]=now();
    }else{
        if(tile&&tileConnection[lane]==h){tileConnection[lane]=nullptr;tileResponseAt[lane]=0;}
        esp_http_client_close(h);esp_http_client_cleanup(h);
    }
    return size;
}
static void *ram(size_t n){return heap_caps_aligned_alloc(16,n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);}
static bool decode(uint8_t *src,int len,uint16_t *dst,bool overlay){
    if(len<8)return false;
    if(!png_sig_cmp(src,0,8)){
        png_image im{};im.version=PNG_IMAGE_VERSION;
        bool ok=png_image_begin_read_from_memory(&im,src,len)&&im.width==256&&im.height==256;
        im.format=PNG_FORMAT_RGBA;
        auto p=(uint8_t*)ram(256*256*4);
        ok=ok&&p&&png_image_finish_read(&im,nullptr,p,0,nullptr);
        if(ok)for(int i=0;i<65536;i++){
            auto c=p+i*4;
            if(!overlay||c[3]>115)dst[i]=((c[0]>>3)<<11)|((c[1]>>2)<<5)|(c[2]>>3);
        }
        free(p);png_image_free(&im);return ok;
    }
    if(overlay||src[0]!=255||src[1]!=216)return false;
    jpeg_dec_config_t conf=DEFAULT_JPEG_DEC_CONFIG();
    conf.output_type=JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t h{};
    if(jpeg_dec_open(&conf,&h))return false;
    jpeg_dec_io_t io{};io.inbuf=src;io.inbuf_len=len;io.outbuf=(uint8_t*)dst;
    jpeg_dec_header_info_t hdr{};int bytes=0;
    bool ok=!jpeg_dec_parse_header(h,&io,&hdr)&&hdr.width==256&&hdr.height==256&&
        !jpeg_dec_get_outbuf_len(h,&bytes)&&bytes==131072&&!jpeg_dec_process(h,&io);
    jpeg_dec_close(h);return ok;
}
#endif
// Fixed-size direct-mapped cache. Only the IO worker opens files.
struct TileHeader { uint32_t magic,x,y,z,style,checksum; };
static uint32_t checksum(const uint16_t *p){
    uint32_t h=2166136261u;
    for(int i=0;i<65536;i++)h=(h^p[i])*16777619u;
    return h;
}
// Workers publish status only. LVGL consumes it on the display thread.
enum Activity { Backup, Cache, ActivityCount };
enum Phase { Idle, Running, Complete, Failed };
static std::atomic<int> activity[ActivityCount]{};
static const char *backupReason="轨迹积累";
struct ActivityScope {
    int index;
    bool ok=false;
    explicit ActivityScope(int i):index(i){if(i>=0)activity[i]=Running;}
    ~ActivityScope(){if(index>=0)activity[index]=ok?Complete:Failed;}
};
static bool diskTile(Tile t,uint16_t *pixels,bool write,uint32_t *stamp=nullptr,bool *complete=nullptr,bool full=true){
    CruiseTimed timed(write?aggDiskWrite:aggDiskRead);
    if(!caching||!pixels)return false;
    ActivityScope notice(write?int(Cache):-1);
    auto &errors=write?writeErrors:readErrors;
#ifdef _WIN32
    auto folder=desktop::folder();
    if(folder.empty()){errors++;return false;}
#else
    CardAccess access(200,write);
    if(!access.held)return false;
    if(board_sdcard_mount()!=ESP_OK){errors++;return false;}
    std::string folder="/sdcard";
#endif
    // Each final directory contains at most 256 Y coordinates for a single X.
    char relative[128];
    snprintf(relative,sizeof relative,"/P4MAP02/s%d/z%d/g%d/x%d/g%d/y%d.bin",
        t.style,t.z,t.x/256,t.x,t.y/256,t.y);
    auto path=folder+relative;
    if(write)for(size_t slash=folder.size()+1;(slash=path.find('/',slash))!=std::string::npos;slash++){
        auto dir=path.substr(0,slash);
#ifdef _WIN32
        if(_mkdir(dir.c_str())&&errno!=EEXIST){errors++;return false;}
#else
        if(mkdir(dir.c_str(),0755)&&errno!=EEXIST){errors++;return false;}
#endif
    }
    if(stamp){struct stat state{};*stamp=!stat(path.c_str(),&state)?uint32_t(state.st_mtime):0;}
    TileHeader h{full?0x504d3031u:0x504d3032u,unsigned(t.x),unsigned(t.y),unsigned(t.z),unsigned(t.style),0};
    auto temporary=path+".tmp";
    auto backup=path+".bak";
    if(!write){struct stat state{};if(stat(path.c_str(),&state)&&errno==ENOENT){
        if(!stat(backup.c_str(),&state))path=backup;
    }}
    FILE *fp=fopen((write?temporary:path).c_str(),write?"wb":"rb");
    if(!fp){if(write||errno!=ENOENT)errors++;return false;}
    bool ok=true;
    if(write){
        h.checksum=checksum(pixels);ok=fwrite(&h,sizeof h,1,fp)==1;
    }else{
        TileHeader old{};
        ok=fread(&old,sizeof old,1,fp)==1&&
           (old.magic==0x504d3031u||old.magic==0x504d3032u)&&
           old.x==h.x&&old.y==h.y&&old.z==h.z&&old.style==h.style;
        if(!ok){fclose(fp);errors++;return false;}
        h=old;
    }
    for(int n=0;ok&&caching&&n<65536;n+=2048){
        auto p=pixels+n;
        ok=(write?fwrite(p,4096,1,fp):fread(p,4096,1,fp))==1;
    }
    if(!write&&ok)ok=fgetc(fp)==EOF&&!ferror(fp);
    if(fclose(fp))ok=false;
    if(!caching)ok=false;
    if(!write&&ok)ok=checksum(pixels)==h.checksum;
    if(write&&ok){
#ifdef _WIN32
        ok=MoveFileExA(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
#else
        ok=rename(temporary.c_str(),path.c_str())==0;
        if(!ok&&errno==EEXIST){
            // FAT cannot replace an existing filename. Keep recovery copy until publish succeeds.
            remove(backup.c_str());
            if(rename(path.c_str(),backup.c_str())==0){
                ok=rename(temporary.c_str(),path.c_str())==0;
                if(ok)remove(backup.c_str());else rename(backup.c_str(),path.c_str());
            }
        }
#endif
    }
    if(!ok){if(write)remove(temporary.c_str());errors++;return false;}
    if(complete)*complete=h.magic==0x504d3031u;
    notice.ok=true;
    if(write)writes++;else hits++;
    return true;
}
static void saveCacheJob(Job &j){
    auto began=esp_timer_get_time();
    j.success[0]=diskTile(j.tile,j.tile.pixels,true,nullptr,nullptr,j.complete);
    j.writeMicros=std::max<int64_t>(1,esp_timer_get_time()-began);
    if(j.success[0]){free(j.tile.pixels);j.tile.pixels=nullptr;}
}
// Counts map HTTP attempts only. All edits happen on the single map worker.
struct Quota { uint32_t day,key,calls[6]; };
static uint32_t dayNumber(){
    auto utc=time(nullptr);
    return utc>1700000000?uint32_t((utc+8*3600)/86400):0;
}
static uint32_t keyId(const char *s){
    uint32_t h=2166136261u;
    while(*s)h=(h^uint8_t(*s++))*16777619u;
    return h;
}
static Quota quota{};
static unsigned updateBudget(){
    uint64_t used=0;for(auto n:quota.calls)used+=n;
    return used<10000?unsigned(10000-used):0;
}
static uint32_t savedCalls;
static int64_t blocked[6];
static unsigned failures[6];
static void resetQuota(){
    auto id=keyId(cfg.key),day=dayNumber();
    if(!day||!cfg.key[0]||(id==quota.key&&day==quota.day))return;
    char name[16];snprintf(name,sizeof name,"q%08x",unsigned(id));
    Quota prior{};
    if(get(name,&prior,sizeof prior)&&prior.day==day&&prior.key==id)quota=prior;
    else quota={day,id,{}};
    savedCalls=0;
    for(int i=0;i<6;i++){blocked[i]=0;failures[i]=0;}
}
static void account(Job &j){
    if(!j.online||!quota.day||strcmp(j.settings.key,cfg.key)||j.day!=quota.day)return;
    for(int i=0;i<2;i++)if(j.attempt[i]){
        int k=(j.tile.style%3)*2+i;
        quota.calls[k]++;savedCalls++;
        if(j.success[i]){failures[k]=0;blocked[k]=0;}
        else{
            failures[k]=std::min(7u,failures[k]+1);
            bool denied=!strcmp(j.result,"地图 HTTP 429")||!strcmp(j.result,"地图 HTTP 403")||
                        !strcmp(j.result,"地图 HTTP 401")||!strcmp(j.result,"地图返回非图片");
            blocked[k]=now()+(denied?(3000LL<<failures[k]):failures[k]<3?500:5000);
        }
    }
    if(savedCalls>=8){
        char name[16];snprintf(name,sizeof name,"q%08x",unsigned(quota.key));
        if(put(name,&quota,sizeof quota))savedCalls=0;
    }
}
static void fetch(Job &j){
    CruiseTimed timed(aggFetch);
    auto &t=j.tile;
    static const char *layers[][2]={{"vec","cva"},{"img","cia"},{"ter","cta"}};
    auto dst=(uint16_t*)ram(131072);
    if(!dst){strcpy(j.result,"瓦片内存不足");return;}
    if(j.labelsOnly){
        if(!t.pixels){free(dst);return;}
        memcpy(dst,t.pixels,131072);free(t.pixels);t.pixels=nullptr;
    }else if(!j.refresh&&j.opts.cache&&diskTile(t,dst,false,&j.checked,&j.complete)){t.pixels=dst;return;}
    if(j.refresh&&diskTile(t,dst,false))j.priorChecksum=checksum(dst);
    if(j.diskOnly){free(dst);return;}
    auto src=(uint8_t*)ram(262144);
    bool complete=false;
    if(src&&dst&&j.online)for(int i=j.labelsOnly?1:0;i<(j.labelsOnly?2:j.baseOnly?1:j.opts.names?2:1);i++){
        char url[450];auto l=layers[t.style%3][i];
        snprintf(url,sizeof url,"https://t0.tianditu.gov.cn/%s_w/wmts?SERVICE=WMTS&REQUEST=GetTile&VERSION=1.0.0&LAYER=%s&STYLE=default&TILEMATRIXSET=w&FORMAT=tiles&TILEMATRIX=%d&TILEROW=%d&TILECOL=%d&tk=%s",l,l,t.z,t.y,t.x,j.settings.key);
        if(i&&j.skipNames)break;
        j.attempt[i]=true;
        int bytes=0;
        {CruiseTimed timer(aggHttp);bytes=request(url,src,262144,nullptr,nullptr,j.lane%kTileLanes);}
        if(bytes>0){CruiseTimed timer(aggDecode);j.success[i]=decode(src,bytes,dst,i);}
        else j.success[i]=false;
        if(!j.success[i]){
            if(bytes<0)snprintf(j.result,sizeof j.result,"地图 HTTP %d",-bytes);
            else strcpy(j.result,!bytes?"瓦片连接或读取失败":src[0]==137||src[0]==255?"瓦片解码失败":"地图返回非图片");
        }
        if(!j.success[i])break;
        t.pixels=dst;
        complete=!j.opts.names||i==1;
    }
    if(j.refresh&&!complete){free(dst);free(src);t.pixels=nullptr;return;}
    j.complete=complete;
    if(complete)j.checked=uint32_t(time(nullptr));
    j.cacheSave=j.opts.cache&&t.pixels&&(!j.refresh||j.priorChecksum!=checksum(dst));
    free(src);if(!t.pixels)free(dst);
}

static bool inside(FILE *fp,int x,int y,long end,char *name){
    uint16_t n=0;uint32_t rings=0;
    if(!fread(&n,2,1,fp)||!n||n>=100||fread(name,1,n,fp)!=n||!fread(&rings,4,1,fp)||rings>10000)return false;
    name[n]=0;
    bool hit=false;
    while(rings--){
        uint32_t size;
        if(!fread(&size,4,1,fp)||size<3||size>200000||ftell(fp)+long(size)*8>end)return false;
        int32_t a[2],b[2],first[2];
        if(!fread(first,8,1,fp))return false;
        memcpy(a,first,8);
        for(unsigned i=1;i<=size;i++){
            if(i==size)memcpy(b,first,8);
            else if(!fread(b,8,1,fp))return false;
            if((a[1]>y)!=(b[1]>y)&&x<a[0]+(double(b[0])-a[0])*(double(y)-a[1])/(double(b[1])-a[1]))hit=!hit;
            memcpy(a,b,8);
        }
    }
    return hit&&ftell(fp)==end;
}
struct VillageEntry {int32_t box[4];uint32_t offset,bytes;};
struct VillageHeader {uint32_t magic,size,stamp,sample,count,crc;};
static uint32_t villageHash(uint32_t h,const void *data,size_t bytes){
    auto p=(const uint8_t*)data;
    while(bytes--)h=(h^*p++)*16777619u;
    return h;
}
// Worker-owned. TF copies may change timestamps, so check the original three content probes.
static bool indexedVillage(FILE *fp,FILE *idx,int x,int y,Job &j){
    static VillageHeader cached{};
    static VillageEntry *entries=nullptr;
    VillageHeader h{};
    if(fread(&h,sizeof h,1,idx)!=1||h.magic!=0x31495650||!h.count||h.count>262144||
       h.size<64||h.size>INT_MAX||fseek(fp,0,SEEK_END)||ftell(fp)!=long(h.size)||
       fseek(idx,0,SEEK_END)||ftell(idx)!=long(sizeof h+h.count*sizeof(VillageEntry)))return false;
    uint32_t hash=2166136261u;
    for(uint32_t pos:{0u,unsigned((h.size-64)/2),unsigned(h.size-64)}){
        uint8_t buf[64];
        if(fseek(fp,pos,SEEK_SET)||fread(buf,64,1,fp)!=1)return false;
        hash=villageHash(hash,buf,64);
    }
    if(hash!=h.sample)return false;
    if(!entries||memcmp(&cached,&h,sizeof h)){
        cached={};free(entries);entries=(VillageEntry*)ram(h.count*sizeof(VillageEntry));
        if(!entries){strcpy(j.result,"村界内存不足");return false;}
        if(fseek(idx,sizeof h,SEEK_SET))return false;
        hash=2166136261u;
        uint32_t next=8;
        for(uint32_t k=0;k<h.count&&villages;){
            unsigned n=std::min<unsigned>(512,h.count-k);
            if(fread(entries+k,sizeof(VillageEntry),n,idx)!=n)return false;
            hash=villageHash(hash,entries+k,n*sizeof(VillageEntry));
            for(unsigned a=0;a<n;a++){
                auto &e=entries[k++];
                if(e.offset!=next+20||e.bytes<8||e.bytes>4194304||uint64_t(e.offset)+e.bytes>h.size)return false;
                next=e.offset+e.bytes;
            }
        }
        if(hash!=h.crc||next!=h.size)return false;
        cached=h;
    }
    for(uint32_t k=0;k<h.count&&villages;k++){
        auto &e=entries[k];auto b=e.box;
        if(x<b[0]||x>b[2]||y<b[1]||y>b[3])continue;
        char name[100];
        if(fseek(fp,e.offset,SEEK_SET))return false;
        if(inside(fp,x,y,e.offset+e.bytes,name)){strcpy(j.result,name);return true;}
        if(ferror(fp)||ftell(fp)!=long(e.offset+e.bytes))return false;
    }
    strcpy(j.result,"未匹配村界");
    return true;
}
static void lookup(Job &j){
    strcpy(j.result,"村界 --");
    if(!villages)return;
#ifdef _WIN32
    FILE *fp=fopen((desktop::folder()+"/villages.p4v").c_str(),"rb");
#else
    CardAccess access(120,false);
    if(!access.held){strcpy(j.result,"TF 忙");return;}
    const char *path="/sdcard/p4jk/admin/villages.p4v";
    FILE *fp=fopen(path,"rb");
    if(!fp&&board_sdcard_mount()==ESP_OK)fp=fopen(path,"rb");
#endif
    if(!fp){villageErrors++;strcpy(j.result,"村界包打不开");return;}
    int x=lround(j.fix.lon*1e5),y=lround(j.fix.lat*1e5);
    char magic[8],name[100];int32_t h[5];
    if(fread(magic,8,1,fp)!=1||memcmp(magic,"P4VILL01",8)){villageErrors++;fclose(fp);return;}
#ifdef _WIN32
    FILE *idx=fopen((desktop::folder()+"/villages.p4i").c_str(),"rb");
#else
    FILE *idx=fopen("/sdcard/p4jk/admin/villages.p4i","rb");
#endif
    if(idx){
        strcpy(j.result,"村界索引或数据异常");
        bool ok=indexedVillage(fp,idx,x,y,j);
        fclose(idx);
        if(ok){fclose(fp);return;}
        villageErrors++;
    }else strcpy(j.result,"村界索引打不开");
    // Keep the legacy scan for small standalone packs only.
    if(fseek(fp,0,SEEK_END)||ftell(fp)<8||ftell(fp)>1048576||fseek(fp,8,SEEK_SET)){
        if(!idx)villageErrors++;
        fclose(fp);return;
    }
    strcpy(j.result,"未匹配村界");
    {
        while(villages&&fread(h,20,1,fp)){
            auto pos=ftell(fp);
            if(pos<0||pos>1000000000||h[4]<6||h[4]>16000000){villageErrors++;break;}
            long end=pos+h[4];
            if(x>=h[0]&&x<=h[2]&&y>=h[1]&&y<=h[3]&&inside(fp,x,y,end,name)){
                strcpy(j.result,name);break;
            }
            if(fseek(fp,end,SEEK_SET)){villageErrors++;break;}
        }
    }
    if(ferror(fp))villageErrors++;
    fclose(fp);
}
// 持久轨迹池作业（kind=4）：/sdcard/P4TRACK.BIN = 12 字节头 + 连续 40 字节 ReportPoint 记录（含校验与气压海拔）。
// v1（36 字节无海拔）旧文件在首次写入时迁移为 v2，旧文件备份为 P4TRACK.OLD。
// j.spoolInit：验证或重建池文件，截掉坏尾/半截尾，返回池尾游标与末尾位置；
// 否则把 j.page 缓冲中的 j.spoolCount 条记录追加到池尾；如池内已无未确认记录则截回 12 字节头，避免无限增长。
static void archive(Job &j){
    ActivityScope notice(Backup);
    auto p=j.page;
#ifdef _WIN32
    auto dir=desktop::folder();
    if(dir.empty())return;
#else
    CardAccess lock(200,true);
    if(!lock.held||board_sdcard_mount()!=ESP_OK)return;
    std::string dir="/sdcard";
#endif
    auto path=dir+"/P4TRACK.BIN",old=dir+"/P4TRACK.OLD";
    SpoolHeader head{spoolMagic,spoolVersion,sizeof(ReportPoint),0};
    auto resetPool=[&]()->bool{
        remove(old.c_str());rename(path.c_str(),old.c_str());
        FILE *n=fopen(path.c_str(),"w+b");
        if(!n)return false;
        bool ok=fwrite(&head,sizeof head,1,n)==1&&fflush(n)==0;
        ok=fclose(n)==0&&ok;
        return ok;
    };
    if(j.spoolCompact)resetPool();
    FILE *fp=fopen(path.c_str(),"r+b");
    if(!fp){fp=fopen(path.c_str(),"w+b");if(!fp)return;}
    uint32_t size=0,slots=0;long long tailTrip=0;uint32_t tailId=0;
    bool ok=true;
    if(fseek(fp,0,SEEK_END))ok=false;
    if(ok){auto s=ftell(fp);ok=s>=0;if(ok)size=uint32_t(s);}
    bool valid=false,legacy=false;
    if(ok&&size>=sizeof(SpoolHeader)&&!fseek(fp,0,SEEK_SET)){
        SpoolHeader h{};
        if(fread(&h,sizeof h,1,fp)==1&&h.magic==spoolMagic){
            if(h.version==spoolVersion&&h.recSize==sizeof(ReportPoint))valid=true;
            else if(h.version==1&&h.recSize==sizeof(LegacyReportPoint))legacy=true;
        }
    }
    if(ok&&legacy){
        // v1（36 字节，无海拔）迁移为 v2（40 字节）：写临时文件，成功后旧文件备份为 P4TRACK.OLD。
        fclose(fp);fp=nullptr;
        std::string tmp=dir+"/P4TRACK.TMP";
        bool mig=false;
        FILE *in=fopen(path.c_str(),"rb");
        if(in){
            FILE *out=fopen(tmp.c_str(),"w+b");
            if(out){
                mig=fwrite(&head,sizeof head,1,out)==1;
                SpoolHeader h{};
                if(mig)mig=fread(&h,sizeof h,1,in)==1;
                LegacyReportPoint l{};
                while(mig&&fread(&l,sizeof l,1,in)==1){
                    if(l.check!=reportCheckBytes(&l,sizeof l))break;
                    ReportPoint r=fromLegacy(l);
                    if(fwrite(&r,sizeof r,1,out)!=1){mig=false;break;}
                }
                if(mig)mig=fflush(out)==0;
                if(fclose(out)!=0)mig=false;
            }
            if(fclose(in)!=0)mig=false;
        }
        if(mig){
            remove(old.c_str());
            if(rename(path.c_str(),old.c_str())==0&&rename(tmp.c_str(),path.c_str())==0)valid=true;
            else remove(tmp.c_str());
        }else remove(tmp.c_str());
        if(valid){
            fp=fopen(path.c_str(),"r+b");
            if(fp&&!fseek(fp,0,SEEK_END)){auto s=ftell(fp);if(s>=0)size=uint32_t(s);}
        }else size=0;
        if(!fp)fp=fopen(path.c_str(),"r+b");
        if(!fp)fp=fopen(path.c_str(),"w+b");
        if(!fp){j.success[0]=false;notice.ok=false;return;}
    }
    if(ok&&!valid){
        // 新文件、旧格式或头部损坏：旧文件备份为 P4TRACK.OLD，重新建立。
        fclose(fp);fp=nullptr;
        if(size>0||!valid){
            ok=resetPool();
            if(!ok){j.success[0]=false;notice.ok=false;return;}
            fp=fopen(path.c_str(),"r+b");
            if(!fp){j.success[0]=false;notice.ok=false;return;}
        }
    }
    if(ok&&valid){
        // 逐条校验，遇到坏记录或半截尾就截到上一条末尾。
        uint32_t pos=sizeof(SpoolHeader);
        ReportPoint r{};
        while(ok&&fseek(fp,(long)pos,SEEK_SET)==0&&fread(&r,sizeof r,1,fp)==1){
            if(r.check!=reportCheck(r))break;
            tailTrip=reportTrip(r);tailId=r.id;slots++;pos+=sizeof r;
        }
        if(ok&&pos!=size){if(!spoolTruncate(fp,pos))ok=false;size=pos;}
    }
    uint32_t end=uint32_t(sizeof(SpoolHeader)+size_t(slots)*sizeof(ReportPoint));
    if(ok&&!valid){
        // 走重建分支后 slots=0，end=头部。
        end=sizeof(SpoolHeader);size=end;
    }
    if(ok&&j.spoolInit){
        j.spoolWritten=end;j.diskTrip=tailTrip;j.diskId=tailId;j.spoolLoaded=slots;
        j.success[0]=fclose(fp)==0;fp=nullptr;
        notice.ok=j.success[0];return;
    }
    if(ok&&j.spoolCount&&p){
        auto records=(const ReportPoint*)p->points;
        if(fseek(fp,0,SEEK_END))ok=false;
        for(unsigned i=0;ok&&i<j.spoolCount;i++){
            ReportPoint r=records[i];r.check=reportCheck(r);
            if(fwrite(&r,sizeof r,1,fp)!=1){ok=false;break;}
            tailTrip=reportTrip(r);tailId=r.id;slots++;end+=sizeof r;
        }
        if(ok)ok=fflush(fp)==0;
    }
    long long ackTrip=j.ackTrip;uint32_t ackId=j.ackId;
    uint32_t keep=end;
    if(ok&&(slots==0||!reportAfter(tailTrip,tailId,ackTrip,ackId))){
        // 池里所有记录都已被服务端确认：回收文件，仅保留头部。
        if(spoolTruncate(fp,sizeof(SpoolHeader))){keep=sizeof(SpoolHeader);tailTrip=0;tailId=0;slots=0;}
    }
    j.spoolWritten=keep;j.diskTrip=tailTrip;j.diskId=tailId;j.spoolLoaded=slots;
    j.success[0]=ok&&fclose(fp)==0;
    notice.ok=j.success[0];
}
// The range endpoint returns a flat array of numeric point records.
// Read only the required fields, keeping the HTTP page in external RAM.
static bool parseRange(char *buf,Page &p){
    auto number=[](const char *row,const char *key)->double{
        auto at=strstr(row,key);
        if(!at)return -1e30;
        at=strchr(at,':');
        if(!at)return -1e30;
        char *end=nullptr;
        double n=strtod(at+1,&end);
        return end==at+1?-1e30:n;
    };
    auto start=strstr(buf,"\"points\"");
    auto flag=strstr(buf,"\"has_more\"");
    double snap=number(buf,"\"snapshot\"");
    if(!start||!flag||!(snap>=0&&snap<=9e15))return false;
    flag=strchr(flag,':');
    if(!flag)return false;
    flag+=1+strspn(flag+1," \t\r\n");
    p.more=!strncmp(flag,"true",4);
    if(!p.more&&strncmp(flag,"false",5))return false;
    p.snapshot=(long long)snap;
    auto row=strchr(start,'[');
    if(!row)return false;
    auto stop=strchr(row,']');
    if(!stop)return false;
    *stop=0;
    while((row=strchr(row,'{'))){
        auto end=strchr(row,'}');
        if(!end||p.size>=1000)return false;
        *end=0;
        double x=number(row,"\"lon\""),y=number(row,"\"lat\""),ms=number(row,"\"time_ms\""),seq=number(row,"\"cursor\"");
        if(!(x>=-180&&x<=180&&y>=-90&&y<=90&&ms>0&&ms<4294967296000.&&seq>p.cursor&&seq<=snap))return false;
        p.cursor=(long long)seq;
        p.points[p.size++]={int32_t(lround(y*1e7)),int32_t(lround(x*1e7)),uint32_t(ms/1000)};
        row=end+1;
    }
    return !p.more||p.size;
}
static void readRange(Job &j){
    char url[448];
    auto &p=*j.page;
    snprintf(url,sizeof url,"%s/api/range/points?device=%s&from=%s&to=%s&after=%lld&snapshot=%lld",
        j.settings.url,j.settings.device,dayText(j.first).c_str(),dayText(j.last).c_str(),p.cursor,p.snapshot);
    constexpr int limit=768*1024;
    auto buf=(uint8_t*)ram(limit+1);
    if(!buf)return;
    int len=request(url,buf,limit);
    if(len>0&&len<limit){buf[len]=0;j.success[0]=parseRange((char*)buf,p);}
    free(buf);
}
static bool addPage(Page &p){
    if(cloudCount+p.size>cloudLimit){
        unsigned limit=cloudCount+p.size+4096;
#ifdef _WIN32
        auto data=(Point*)realloc(cloud,limit*sizeof(Point));
#else
        if(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)<(limit-cloudLimit)*sizeof(Point)+2097152u)return false;
        auto data=(Point*)heap_caps_realloc(cloud,limit*sizeof(Point),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#endif
        if(!data)return false;
        cloud=data;cloudLimit=limit;
    }
    if(!p.size)return true;
    for(unsigned a=0;a<p.size;a++){
        auto xy=project(p.points[a]);
        p.points[a].lon=xy.x;p.points[a].lat=xy.y;
    }
    std::sort(p.points,p.points+p.size,[](Point a,Point b){return a.ts<b.ts;});
    unsigned i=cloudCount,k=p.size;
    while(k){
        if(i&&cloud[i-1].ts>p.points[k-1].ts){cloud[i+k-1]=cloud[i-1];--i;}
        else {cloud[i+k-1]=p.points[k-1];--k;}
    }
    cloudCount+=p.size;
    return true;
}
static bool configured(const Config &s){
    return !strncmp(s.url,"https://",8)&&s.url[8]&&*s.token&&*s.device&&
        !strpbrk(s.url," \r\n?#@")&&!strpbrk(s.token,"\r\n")&&
        strspn(s.device,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==strlen(s.device);
}
#ifdef _WIN32
static Job simulate(Job j){
    auto hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if(j.kind==3)readRange(j);
    else if(j.kind==4)archive(j);
    else if(j.kind==5)saveCacheJob(j);
    else if(j.kind==2)lookup(j);
    else if(j.kind==1)strcpy(j.result,"模拟不上传");
    else fetch(j);
    if(SUCCEEDED(hr))CoUninitialize();
    return j;
}
#else
// Only the upload worker owns this volatile queue. Latest fix goes first.
// 采样点已由 sample() 进入 PSRAM 待传环并陆续落盘到 TF 池；这里按 (数据集,序号) 顺序取最旧的 10 条上传，
// 收到服务端确认后才从环中弹出并推进持久游标。重启后环为空时从 TF 池回放未确认记录补传。
static void sendFix(Job &j){
    auto &s=j.settings;auto f=j.fix;
    j.follow=false;j.followKnown=false;j.ringAck=false;j.ackTrip=0;j.ackId=0;
    strcpy(j.result,"上报未确认");
    if(!reporting||!configured(s))return;
    long long ms=j.fixTimeMs?j.fixTimeMs:(long long)time(nullptr)*1000;
    bool stale=!j.parkingEpoch&&f.stamp&&esp_timer_get_time()-f.stamp>diagnostics::gpsFreshUs();
    ReportPoint batch[10]{};
    bool replay=false;
    unsigned take=0;
    if(spoolEnd.load()>sizeof(SpoolHeader)&&reportAfter(diskTrip.load(),diskId.load(),spoolAckTrip.load(),spoolAckId.load())){
        replay=true;take=spoolReadAfter(batch,10);   // 先补传 TF 池里更早的未确认记录
    }
    if(!take){replay=false;take=reportFront(batch,10);}
    if(stale&&!take&&!followTrack.load())return;
    // 停车末点每个停车周期只补造一次，避免停车期间反复生成重复点。
    static unsigned parkedSynthesized{};
    bool parkedDone=j.parkingEpoch&&parkedSynthesized==j.parkingEpoch;
    if(!take&&j.online&&f.accuracy>=0&&f.accuracy<=50&&now()-reportLastAt.load()>=1000&&!parkedDone&&
       (!stale||followTrack.load()||j.parkingEpoch)){
        if(j.parkingEpoch)parkedSynthesized=j.parkingEpoch;
        reportSample(f,ms);
        replay=false;take=reportFront(batch,10);
    }
    if(!j.online){strcpy(j.result,"等待网络");return;}
    if(!take){strcpy(j.result,"等待有效定位精度");return;}
    struct Buffers {char body[4096],reply[1536];};
    static auto buffers=(Buffers*)ram(sizeof(Buffers));
    if(!buffers)return;
    auto &body=buffers->body;
    auto &reply=buffers->reply;
    memset(reply,0,sizeof reply);
    char trip[48],url[220];
    long long tripMs=reportTrip(batch[0]);
    snprintf(trip,sizeof trip,"p4-%lld",tripMs);
    snprintf(url,sizeof url,"%s/api/batch",s.url);
    int used=snprintf(body,sizeof body,
        "{\"device_id\":\"%s\",\"dataset_id\":\"%s\",\"trips\":[{\"id\":\"%s\",\"started_ms\":%lld,\"ended_ms\":null,\"end_reason\":null,\"revision\":1}],"
        "\"live\":{\"lat\":%.7f,\"lon\":%.7f,\"time_ms\":%lld},\"points\":[",
        s.device,trip,trip,tripMs,f.lat,f.lon,ms);
    unsigned ids[10]{};
    for(unsigned i=0;i<take;i++){
        auto &r=batch[i];
        ids[i]=r.id;
        long long tm=(long long)r.ts*1000;
        char speed[24]="null",course[24]="null",altitude[24]="null";
        if(r.speed>=0)snprintf(speed,sizeof speed,"%.2f",r.speed/100.0/3.6);
        if(r.course>=0)snprintf(course,sizeof course,"%.2f",r.course/100.0);
        if(r.altitude!=reportAltitudeUnknown)snprintf(altitude,sizeof altitude,"%d",int(r.altitude));
        int len=snprintf(body+used,sizeof body-used,
            "%s{\"id\":%u,\"trip_id\":\"%s\",\"time_ms\":%lld,\"elapsed_ms\":%lld,\"lat\":%.7f,\"lon\":%.7f,\"accuracy_m\":%.2f,\"gps_altitude_m\":%s,\"vertical_accuracy_m\":null,\"speed_mps\":%s,\"bearing_deg\":%s,\"satellites\":null,\"segment_start\":%d}",
            i?",":"",unsigned(r.id),trip,tm,std::max(0LL,tm-tripMs),r.lat/1e7,r.lon/1e7,r.accuracy/100.0,altitude,speed,course,int((r.flags&1)||r.id==1));
        if(len<0||size_t(used+len)+3>sizeof body)return;
        used+=len;
    }
    strcpy(body+used,"]}");
    ReportTurn turn;
    if(!turn.ready){strcpy(j.result,"等待地图连接释放");return;}
    if(!request(url,(uint8_t*)reply,sizeof reply-1,body,s.token))return;
    auto root=cJSON_Parse(reply);
    if(!root){printf("[P4-REPORT] stage=parse_response invalid JSON\n");return;}
    auto same=[&](const char *key,const char *v){auto str=cJSON_GetStringValue(cJSON_GetObjectItem(root,key));return str&&!strcmp(str,v);};
    auto ack=cJSON_GetObjectItem(root,"acked_ids");
    bool ok=cJSON_IsTrue(cJSON_GetObjectItem(root,"ok"))&&same("device_id",s.device)&&same("dataset_id",trip)&&cJSON_GetArraySize(ack)==int(take);
    for(unsigned i=0;ok&&i<take;i++)ok=cJSON_GetNumberValue(cJSON_GetArrayItem(ack,i))==ids[i];
    if(ok&&take){
        long long atrip=reportTrip(batch[take-1]);uint32_t aid=batch[take-1].id;
        reportAckPop(atrip,aid);
        spoolAckTrip.store(atrip);spoolAckId.store(aid);
        j.ringAck=true;j.ackTrip=atrip;j.ackId=aid;
        strcpy(j.result,"上报成功");
    }
    if(!ok)printf("[P4-REPORT] stage=acknowledgement expected=%u received=%d\n",take,cJSON_GetArraySize(ack));
    j.success[0]=ok;
    bool follow=!j.parkingEpoch&&cJSON_GetNumberValue(cJSON_GetObjectItem(root,"follow_ms"))>0;
    j.skipNames=follow||reportCount()>=reportFastBacklog;
    j.followKnown=!j.parkingEpoch;j.follow=follow;
    if(!j.parkingEpoch){
        static int64_t lastLogAt;
        auto logAt=now();
        if(logAt-lastLogAt>=10000||!ok){
            lastLogAt=logAt;
            printf("[P4-DIAG][report] batch=%u ring=%u dropped=%u pool=%u follow=%d ok=%d replay=%d\n",
                take,reportCount(),reportDropped.load(),unsigned(spoolEnd.load()),int(follow),int(ok),int(replay));
        }
    }
    cJSON_Delete(root);
}
static QueueHandle_t uploads,receipts;
static void uploadWorker(void*){
    Job j{};
    while(xQueueReceive(uploads,&j,portMAX_DELAY)){
        {CruiseTimed t(aggUpload);sendFix(j);}
        static bool confirmed=false;
        if(j.online&&(!j.success[0]||!confirmed)){
            printf("[P4-REPORT] %s result=%s\n",j.success[0]?"confirmed":"not confirmed",j.result);
        }
        confirmed=j.success[0];
        xQueueOverwrite(receipts,&j);
        printf("[P4-MEM][stack] cruise_report_free=%u bytes\n",
            unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    }
}
static void worker(void* arg){
    unsigned lane=unsigned((intptr_t)arg);
    if(lane>=kTileLanes||!jobs[lane])vTaskDelete(nullptr);
    Job job{};
    for(;;){
        if(!xQueueReceive(jobs[lane],&job,pdMS_TO_TICKS(100))){
            serviceTileConnection(lane);continue;
        }
        job.lane=static_cast<unsigned char>(lane);
        if(job.queuedAt)aggQueue.add(esp_timer_get_time()-job.queuedAt);
        while(reportPause.load()!=0){serviceTileConnection(lane);vTaskDelay(pdMS_TO_TICKS(25));}
        {CruiseTimed t(aggIo);
        if(job.kind==3)readRange(job);
        else if(job.kind==4)archive(job);
        else if(job.kind==5)saveCacheJob(job);
        else if(job.kind==2)lookup(job);
        else fetch(job);}
        xQueueSend(done,&job,portMAX_DELAY);
        if(lane)printf("[P4-MEM][stack] cruise_io1_free=%u bytes map_http_used=%u\n",
            unsigned(uxTaskGetStackHighWaterMark(nullptr)),10000u-updateBudget());
        else printf("[P4-MEM][stack] cruise_io_free=%u bytes map_http_used=%u\n",
            unsigned(uxTaskGetStackHighWaterMark(nullptr)),10000u-updateBudget());
    }
}
#endif
static Fix fix;
static int satCount;
Fix selectFix(Fix onboard){
    Fix selected{};
#ifdef _WIN32
    selected=fix;
#else
    portENTER_CRITICAL(&diagnostics::guard);
    selected=fix;
    portEXIT_CRITICAL(&diagnostics::guard);
#endif
    auto fresh=[](Fix value){return value.stamp&&esp_timer_get_time()-value.stamp<diagnostics::gpsFreshUs();};
    if(fresh(selected))return selected;
    if(fresh(onboard))return onboard;
    return {};
}
static char village[100]="--",report[100]="--";
static int drive,rest;
static bool clockKnown,clockPark,movedThisBoot,parkedForMenu;
struct ParkingPause {
    bool parked{},recorded{},acknowledged{},reported{};
    unsigned epoch{};
    Fix finalFix{};
    long long timeMs{};
    void observe(bool stopped,const Fix &f,long long ms){
        if(stopped==parked)return;
        parked=stopped;recorded=acknowledged=reported=false;++epoch;
        if(stopped){finalFix=f;timeMs=ms;}
    }
    void acknowledge(unsigned ticket,bool success,bool pending){
        if(parked&&ticket==epoch&&success&&!pending)acknowledged=true;
    }
};
static ParkingPause parkingPause;
static char readings[7][100];
static double km;
static const int reminderPoints[]={3600,7200,10800,11400,12000,12600,13200,13500,13800,14100,14400};
static int reminder=-1;
static int64_t reminderUntil;
struct DriveSaved {
    uint32_t magic=0x44525631;
    int elapsed{},parkedSeconds{};
    bool active{},parked{};
    double distance{};
    int64_t utc{};
};
static bool driveLoaded;
static int64_t driveSavedAt;
static void finishDrive(){
    drive=rest=0;km=0;clockKnown=clockPark=movedThisBoot=false;
    reminder=-1;reminderUntil=0;
}
struct StopEvidence {
    int64_t since=-1,lastStamp{},lastSeen{};
    double lat{},lon{};
    bool observe(int64_t t,const Fix &f){
        bool valid=f.stamp&&std::isfinite(f.lat)&&std::isfinite(f.lon)&&std::isfinite(f.speed)&&f.speed>=0&&
            std::isfinite(f.accuracy)&&f.accuracy>=0&&f.accuracy<=50;
        if(!valid){
            // 精度抖动或单次差分无效时保留已累计的停车确认，断更超过3.5秒才清零。
            if(since>=0&&t-lastSeen>3500)since=-1;
            return false;
        }
        if(f.stamp==lastStamp){if(t-lastSeen>3500)since=-1;return false;}
        if(lastSeen&&t-lastSeen>3500)since=-1;
        lastStamp=f.stamp;lastSeen=t;
        if(f.speed>=1){since=-1;return false;}
        if(since<0){since=t;lat=f.lat;lon=f.lon;return false;}
        double dy=(f.lat-lat)*111320.;
        double dx=(f.lon-lon)*111320.*cos(lat*3.141592653589793/180.);
        if(dx*dx+dy*dy>400){since=t;lat=f.lat;lon=f.lon;return false;}
        return t-since>=30000;
    }
};
struct MoveEvidence {
    int64_t since=-1,lastStamp{},lastSeen{};
    double lat{},lon{};
    bool confirmed{};
    bool observe(int64_t t,const Fix &f){
        bool valid=f.stamp&&std::isfinite(f.lat)&&std::isfinite(f.lon)&&
            std::isfinite(f.speed)&&f.speed>=3&&std::isfinite(f.accuracy)&&f.accuracy>=0&&f.accuracy<=50;
        if(!valid){since=-1;confirmed=false;return false;}
        if(f.stamp==lastStamp){
            if(t-lastSeen>3500){since=-1;confirmed=false;}
            return confirmed;
        }
        if(lastSeen&&t-lastSeen>3500){since=-1;confirmed=false;}
        lastStamp=f.stamp;lastSeen=t;
        if(since<0){since=t;lat=f.lat;lon=f.lon;return false;}
        double dy=(f.lat-lat)*111320.;
        double dx=(f.lon-lon)*111320.*cos(lat*3.141592653589793/180.);
        if(t-since>=5000&&dx*dx+dy*dy>=225)confirmed=true;
        return confirmed;
    }
};
static MoveEvidence moveEvidence;
static StopEvidence stopEvidence;
static void advanceDrive(int dt,bool valid,double speed,bool parkConfirmed=true,bool moveConfirmed=true){
    dt=std::max(0,dt);
    bool moving=valid&&speed>=3&&moveConfirmed;
    if(moving)movedThisBoot=true;
    if(!movedThisBoot&&!clockPark){
        if(clockKnown&&valid&&speed<1&&parkConfirmed){
            // 本次开机尚未确认起步，但已确认停稳：进入休息计时，重启或熄火后再停车也能开始20分钟倒计时。
            clockPark=true;
        }else{
            // Retain an existing driving cycle across reboot; a restored parking state keeps counting rest.
            if(clockKnown&&rest<1200)drive=std::min(604800,drive+dt);
            return;
        }
    }
    if(moving){
        if(rest>=1200){drive=rest=0;km=0;clockKnown=false;reminder=-1;}
        if(!clockKnown)dt=0;
        clockKnown=true;clockPark=false;
        km+=dt*speed/3600.;
    }else if(valid&&speed<1&&clockKnown&&parkConfirmed)clockPark=true;
    if(!clockKnown)return;
    if(clockPark){
        int until=std::max(0,1200-rest);
        drive=std::min(604800,drive+std::min(dt,until));
        rest=std::min(1380,rest+dt);
        if(rest>=1380)finishDrive();
    }else{drive=std::min(604800,drive+dt);rest=0;}
}
static void persistDrive(){
    int64_t utc=time(nullptr);
    if(utc<1700000000)return;
    DriveSaved saved;
    saved.elapsed=drive;saved.parkedSeconds=rest;
    saved.active=clockKnown;saved.parked=clockPark;saved.distance=km;saved.utc=utc;
    if(put("driveClock",&saved,sizeof saved))driveSavedAt=now();
}
static void restoreDrive(){
    if(driveLoaded)return;
    driveLoaded=true;
    DriveSaved saved;
    if(!get("driveClock",&saved,sizeof saved)||saved.magic!=0x44525631||
       saved.elapsed<0||saved.elapsed>604800||saved.parkedSeconds<0||saved.parkedSeconds>=1380||
       !std::isfinite(saved.distance)||saved.distance<0)return;
    drive=saved.elapsed;rest=saved.parkedSeconds;clockKnown=saved.active;
    clockPark=saved.parked;km=saved.distance;
    // Powered-off time continues the cycle; a saved parking state also keeps its rest progress.
    int64_t utc=time(nullptr);
    if(clockKnown&&utc>=saved.utc&&saved.utc>1700000000){
        int64_t gap=std::min<int64_t>(utc-saved.utc,604800);
        if(clockPark){
            int until=std::max(0,1200-rest);
            drive=std::min<int64_t>(604800,drive+std::min<int64_t>(gap,until));
            rest=std::min<int64_t>(1380,rest+gap);
            if(rest>=1380)finishDrive();
        }else if(rest<1200){
            drive=std::min<int64_t>(604800,drive+gap);
            if(gap>30){rest=0;clockPark=false;}
        }
    }
}

static int64_t lastSample,reportAt,villageAt;
static bool movingConfirmed;
static bool busy;
static unsigned laneMask; // 非 WIN32：位掩码记录在途通道；WIN32 仅用 busy
// 各通道当前在途的瓦片任务（仅瓦片类 Job 占用通道；写盘/归档/上报等独占任务要求全空闲）
static bool laneTileActive[kTileLanes];
static Tile laneTile[kTileLanes];
static bool lanesFull(){
#ifdef _WIN32
    return busy;
#else
    unsigned lanes=mapLanes?mapLanes:1;
    unsigned mask=lanes>=32?~0u:(1u<<lanes)-1u;
    return (laneMask&mask)==mask;
#endif
}
static bool lanesIdle(){
#ifdef _WIN32
    return !busy;
#else
    return laneMask==0;
#endif
}
static int laneFree(){
#ifdef _WIN32
    return busy?-1:0;
#else
    unsigned lanes=mapLanes?mapLanes:1;
    for(unsigned i=0;i<lanes&&i<kTileLanes;i++)if(!(laneMask&(1u<<i)))return int(i);
    return -1;
#endif
}
static bool tileInflight(int x,int y,int z,int style){
    for(unsigned i=0;i<kTileLanes;i++)
        if(laneTileActive[i]&&laneTile[i].x==x&&laneTile[i].y==y&&
           laneTile[i].z==z&&laneTile[i].style==style)return true;
    return false;
}
static void sample(){
    auto t=now();
    diagnostics::Snapshot data{};
#ifdef _WIN32
    if(sensors[1].online)data.fix={36.6512,117.1201,double(sensors[1].value),-1,-1,esp_timer_get_time()};
    for(int i=0;i<7;i++)if(sensors[i].online)
        snprintf(data.row[i],100,"%.2f %s",sensors[i].value/(i==6?100.:1.),sensors[i].unit);
    data.stamp=esp_timer_get_time();
#else
    portENTER_CRITICAL(&diagnostics::guard);
    data=diagnostics::latest;
    portEXIT_CRITICAL(&diagnostics::guard);
#endif
    auto fresh=[](Fix f){return f.stamp&&esp_timer_get_time()-f.stamp<diagnostics::gpsFreshUs();};
    Fix selected=fresh(data.fix)?data.fix:Fix{};
    if(data.stamp&&esp_timer_get_time()-data.stamp<diagnostics::gpsFreshUs()&&strstr(data.row[0],"横滚")&&!strstr(data.row[0],"待校准")){
        double a;
        if(sscanf(data.row[0],"%lf",&a)==1&&a>=0&&a<360&&std::isfinite(a))selected.course=a;
    }
#ifdef _WIN32
    fix=selected;
#else
    portENTER_CRITICAL(&diagnostics::guard);
    fix=selected;
    portEXIT_CRITICAL(&diagnostics::guard);
#endif
    for(int i=0;i<7;i++)snprintf(readings[i],100,"%s",data.stamp&&esp_timer_get_time()-data.stamp<diagnostics::gpsFreshUs()&&*data.row[i]?data.row[i]:"--");
#ifndef _WIN32
    satCount=data.stamp&&esp_timer_get_time()-data.stamp<diagnostics::gpsFreshUs()?int(data.gps.ggaUsed):0;
    altitudeOk=data.stamp&&esp_timer_get_time()-data.stamp<diagnostics::gpsFreshUs()&&data.hasAltitude&&data.altitudeCalibrated&&std::isfinite(data.altitude);
    altitudeM=altitudeOk?data.altitude:0;
#else
    altitudeOk=false;altitudeM=0;
#endif
    if(t-lastSample<1000)return;
    int dt=lastSample?int((t-lastSample)/1000):0;
    lastSample=dt?lastSample+dt*1000:t;
    restoreDrive();
    bool priorPark=clockPark,priorKnown=clockKnown;
    int priorRest=rest;
    bool confirmedStop=stopEvidence.observe(t,fix);
    bool confirmedMove=moveEvidence.observe(t,fix);
    movingConfirmed=confirmedMove;
    if(confirmedStop)parkedForMenu=true;
    else if(confirmedMove)parkedForMenu=false;
    parkingPause.observe(parkedForMenu,fix,(long long)time(nullptr)*1000);
    advanceDrive(dt,fix.stamp&&fix.speed>=0,fix.speed,confirmedStop,confirmedMove);
    if(clockPark!=priorPark||clockKnown!=priorKnown||(rest>=1200&&priorRest<1200)||t-driveSavedAt>=15000)
        persistDrive();
    if(dirty&&t-dirtySince>=30000){flushTrack();if(dirty)dirtySince=t;}
    if(!fix.stamp){sampling.havePrevious=false;sampling.slowSince=-1;strcpy(village,"--");strcpy(report,"--");villageAt=0;return;}
    bool finalPoint=parkingPause.parked&&!parkingPause.recorded;
    bool recorded=false;
    if(history&&cfg.on[2]&&(finalPoint||(!parkingPause.parked&&fix.speed>=3&&sampling.due(lastSample,fix.speed,fix.course)))){
        if(finalPoint){parkingPause.recorded=true;sampling.stopped=true;}
        if(count%16==0)flushTrack();
        auto &p=history[count/16%blocks].p[count%16];
        p={(int32_t)lround(fix.lat*1e7),(int32_t)lround(fix.lon*1e7),(uint32_t)time(nullptr)};
        if(projected)projected[count%capacity]=project(p);
        if(!dirty)dirtySince=t;
        count++;dirty=true;
        if(!(count%16)||sampling.stopped)flushTrack();
        recorded=true;
    }
    // 上报采样：与本地轨迹同一时刻进入待传环；追踪时维持约 1.5 秒快报节奏，未追踪/本地关闭时按 3 秒节奏。
    if(reporting&&fix.accuracy>=0&&fix.accuracy<=50){
        if(finalPoint&&!parkingPause.reported){
            parkingPause.reported=true;
            reportSample(parkingPause.finalFix,parkingPause.timeMs);
        }else if(!parkingPause.parked&&fix.speed>=3&&
                 (recorded||t-reportLastAt.load()>=(followTrack.load()?1500:3000))){
            reportSample(fix,(long long)time(nullptr)*1000);
        }
    }
}

struct Slot {
    Tile tile{};
    lv_image_dsc_t img{};
    lv_obj_t *view{};
    int64_t used{},expires{},labelsAt{};
    bool labelled{};
    uint32_t checked{};
};
static Slot slots[32];
struct Miss {Tile tile;int64_t until;};
static Miss failedTiles[32];
static unsigned failedCursor;
static Miss missing[32];
static int cursorMiss;
static lv_obj_t *driveCard,*driveCaption,*driveDistance,*driveMessage,*driveIcon,*driveDivider;
static lv_obj_t *gauge,*root,*base,*trail,*mark,*hud,*cardLed,*speed,*bearing,*altitudeLabel,*driveBox,*progress,*address,*style,*zoom,*panel,*keyboard,*hint;
static lv_obj_t *fields[4];
static lv_timer_t *timer;
static int level=15;
static int64_t manual,retry;
static bool follow=true;
static double centerX,centerY;
static std::string mapState;
static lv_obj_t *box(lv_obj_t *parent,int x,int y,int w,int h,uint32_t color=0x091827,int radius=12){
    auto o=lv_obj_create(parent);lv_obj_remove_style_all(o);
    lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,h);
    lv_obj_set_style_bg_color(o,lv_color_hex(color),0);
    lv_obj_set_style_bg_opa(o,255,0);lv_obj_set_style_radius(o,radius,0);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_SCROLLABLE);return o;
}
static lv_obj_t *label(lv_obj_t *parent,int x,int y,const char *s,uint32_t color=0xf5faff){
    auto o=lv_label_create(parent);lv_obj_set_style_text_font(o,p4_font(),0);
    lv_obj_set_style_text_color(o,lv_color_hex(color),0);
    lv_label_set_text(o,s);lv_obj_set_pos(o,x,y);return o;
}
static lv_obj_t *button(lv_obj_t *parent,int x,int y,int w,const char *s,lv_event_cb_t cb,int num=0){
    auto b=box(parent,x,y,w,48,0x163047);
    lv_obj_set_style_bg_color(b,lv_color_hex(0x146ada),LV_STATE_PRESSED);
    auto l=label(b,0,0,s);lv_obj_center(l);
    lv_obj_add_event_cb(b,cb,LV_EVENT_CLICKED,(void*)(intptr_t)num);
    return l;
}
static void visible(lv_obj_t *o,bool show){
    if(show)lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);else lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN);
}
// Shared LVGL draw primitives keep all reminder icons at a consistent stroke.
struct ReminderIcon {
    lv_layer_t *layer;
    int x,y;
    lv_color_t color;
    void line(int ax,int ay,int bx,int by){
        lv_draw_line_dsc_t d;lv_draw_line_dsc_init(&d);
        d.color=color;d.width=2;d.round_start=d.round_end=1;
        d.p1.x=x+ax;d.p1.y=y+ay;d.p2.x=x+bx;d.p2.y=y+by;
        lv_draw_line(layer,&d);
    }
    void arc(int dx,int dy,int radius,int first=0,int last=360){
        lv_draw_arc_dsc_t d;lv_draw_arc_dsc_init(&d);
        d.color=color;d.width=2;d.rounded=1;
        d.center={x+dx,y+dy};d.radius=radius;d.start_angle=first;d.end_angle=last;
        lv_draw_arc(layer,&d);
    }
    void frame(int radius){
        lv_draw_rect_dsc_t d;lv_draw_rect_dsc_init(&d);
        d.bg_opa=LV_OPA_TRANSP;d.border_color=color;d.border_width=2;
        d.border_opa=LV_OPA_COVER;d.radius=radius;
        lv_area_t a={x-13,y-13,x+13,y+13};lv_draw_rect(layer,&d,&a);
    }
};
static void drawDriveIcon(lv_event_t *e){
    lv_area_t a;lv_obj_get_coords(driveIcon,&a);
    ReminderIcon icon{lv_event_get_layer(e),(a.x1+a.x2)/2,(a.y1+a.y2)/2,
        lv_obj_get_style_text_color(driveIcon,LV_PART_MAIN)};
    if(clockPark&&rest>=1200){
        icon.arc(0,0,14);
        icon.line(-7,0,-2,5);icon.line(-2,5,8,-6);
    }else if(clockPark){
        icon.frame(5);
        icon.line(-4,8,-4,-8);icon.line(-4,-8,2,-8);
        icon.arc(2,-3,6,270,450);icon.line(2,2,-4,2);
    }else if(drive>=10800){
        icon.line(0,-12,-13,11);icon.line(-13,11,13,11);icon.line(13,11,0,-12);
        icon.line(0,-4,0,2);icon.line(0,6,0,7);
    }else{
        icon.arc(0,0,14);
        icon.line(-11,-3,11,-3);
        icon.arc(0,-3,7,0,180);
        icon.line(0,3,0,12);
    }
}
static uint32_t vehicleColor(double speed){
    if(!std::isfinite(speed)||speed<=0)return 0x9bacbd;
    if(speed<40)return 0x3cdda0;
    if(speed<80)return 0x20caff;
    if(speed<100)return 0xffac45;
    return 0xff6068;
}
#include "TruckImages.inc"
static lv_image_dsc_t truckFrames[8];
static lv_obj_t *truckImage,*truckHalo;
static int truckSelected=-1;
static unsigned vehicleDirection(double course){
    return std::isfinite(course)&&course>=0&&course<360?unsigned((int(lround(course/45.)))%8):0;
}
static void updateVehicle(){
    uint32_t color=vehicleColor(fix.speed);
    lv_obj_set_style_border_color(truckHalo,lv_color_hex(color),0);
    lv_obj_set_style_bg_color(truckHalo,lv_color_hex(color),0);
    unsigned direction=vehicleDirection(fix.course);
    if(truckSelected!=int(direction)){
        lv_image_set_src(truckImage,&truckFrames[direction]);
        truckSelected=direction;
    }
}
static void drawAddressIcon(lv_event_t *e){
    auto object=(lv_obj_t*)lv_event_get_target(e);
    lv_area_t a;lv_obj_get_coords(object,&a);
    ReminderIcon icon{lv_event_get_layer(e),(a.x1+a.x2)/2,(a.y1+a.y2)/2,lv_color_hex(0xe2edf6)};
    icon.arc(0,-3,9,140,400);
    icon.line(-6,2,0,12);icon.line(0,12,6,2);
    icon.arc(0,-3,3);
}
static void showDrive(){
    visible(driveCard,clockKnown&&(movedThisBoot||clockPark));
    if(!clockKnown||(!movedThisBoot&&!clockPark))return;
    bool parked=clockKnown&&clockPark;
    bool complete=parked&&rest>=1200;
    int latest=-1;
    for(int i=0;i<11;i++)if(drive>=reminderPoints[i])latest=i;
    if(latest>reminder){
        reminder=latest;
        if(options.alerts&&!parked)
            reminderUntil=now()+30000;
    }
    bool expanded=parked||(options.alerts&&(drive>=13200||now()<reminderUntil));
    uint32_t color=complete?0x45e78b:parked?0x4baaff:drive>=14400?0xff6068:drive>=13200?0xff8c4b:drive>=10800?0xffc14e:0x20dce8;
    lv_obj_set_size(driveCard,334,expanded?116:58);
    bool hasAddress=address&&!lv_obj_has_flag(lv_obj_get_parent(address),LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(driveCard,(hasAddress?516:574)-(expanded?116:58));
    lv_obj_set_style_border_color(driveCard,lv_color_hex(expanded?color:0x6083a2),0);
    lv_obj_set_style_bg_color(driveCard,lv_color_hex(expanded?(complete?0x103627:parked?0x102c48:drive>=13200?0x3c1c22:drive>=10800?0x392b15:0x0b3042):0x0b1c2c),0);
    lv_obj_set_style_border_opa(driveCard,expanded&&drive>=13200&&!parked?170+int((sin(now()/650.)+1)*42):255,0);
    lv_obj_set_style_text_color(driveIcon,lv_color_hex(color),0);
    lv_obj_set_pos(driveIcon,10,expanded?30:5);
    lv_obj_invalidate(driveIcon);
    lv_obj_set_pos(driveCaption,expanded?54:43,expanded?9:10);
    lv_label_set_text(driveCaption,complete?"休息完成":parked?"休息剩余":drive>=14400?"请安全停车休息":"剩余");
    int left=parked?std::max(0,1200-rest):std::max(0,14400-drive);
    if(!clockKnown)lv_label_set_text(driveBox,"--:--");
    else lv_label_set_text_fmt(driveBox,"%02d:%02d",parked?left/60:left/3600,parked?left%60:left/60%60);
    lv_obj_set_pos(driveBox,expanded?54:90,expanded?32:3);
    lv_obj_set_style_text_font(driveBox,&lv_font_montserrat_32,0);
    lv_obj_set_style_text_color(driveBox,lv_color_hex(expanded?color:0xf5faff),0);
    char distance[32];snprintf(distance,sizeof distance,"%.1f km",km);
    lv_label_set_text(driveDistance,distance);
    lv_obj_set_pos(driveDistance,208,10);
    visible(driveDistance,!expanded);visible(driveDivider,!expanded);
    visible(driveMessage,expanded&&(!parked||complete));
    visible(driveBox,!complete);
    if(complete){lv_obj_set_y(driveCaption,22);lv_obj_set_y(driveMessage,60);}
    lv_label_set_text(driveMessage,complete?"下次移动开始新一轮":parked?"连续休息满 20 分钟":drive>=14400?"已满 4 小时，请安全停车":drive>=13200?"即将满 4 小时，请安排休息":drive>=10800?"请提前寻找安全停车点":"请提前安排途中休息");
    visible(progress,!complete);
    lv_obj_set_pos(progress,expanded?54:10,expanded?102:44);
    lv_obj_set_size(progress,expanded?260:314,expanded?10:8);
    lv_obj_set_style_bg_color(progress,lv_color_hex(color),LV_PART_INDICATOR);
    lv_bar_set_value(progress,std::clamp(parked?rest*100/1200:drive*100/14400,0,100),LV_ANIM_OFF);
}
static bool quotaOpen;
static int detail;
static lv_obj_t *dial,*compassText,*tripText,*detailText,*side;
static void needle(lv_event_t *e){
    auto layer=lv_event_get_layer(e);
    lv_area_t a;lv_obj_get_coords(dial,&a);
    int x=a.x1+65,y=a.y1+65;
    lv_draw_line_dsc_t d;lv_draw_line_dsc_init(&d);
    for(int i=0;i<36;i++){
        double r=i*3.14159265/18;
        int len=i%9?54:48;
        d.width=i%9?2:4;d.color=lv_color_hex(i?0x9ab4cc:0xff6565);
        d.p1.x=x+lround(sin(r)*len);d.p1.y=y-lround(cos(r)*len);
        d.p2.x=x+lround(sin(r)*60);d.p2.y=y-lround(cos(r)*60);
        lv_draw_line(layer,&d);
    }
    if(fix.course<0)return;
    double r=-fix.course*3.14159265/180;
    for(int i=-1;i<=1;i+=2){
        d.color=lv_color_hex(i==1?0xff6464:0xe9f7ff);
        for(int k=0;k<46;k++){
            d.width=std::max(2,18-k*18/46);
            d.p1.x=x+lround(i*sin(r)*k);d.p1.y=y-lround(i*cos(r)*k);
            d.p2.x=x+lround(i*sin(r)*(k+2));d.p2.y=y-lround(i*cos(r)*(k+2));
            lv_draw_line(layer,&d);
        }
    }
}
static void dismiss(){
    quotaOpen=false;detail=0;
    if(panel&&lv_obj_is_valid(panel))lv_obj_delete(panel);
    panel=nullptr;keyboard=nullptr;hint=nullptr;
}
static void start();
static void updateDetails(){
    if(!detail||!panel)return;
    char b[768];
    if(detail==1)snprintf(b,sizeof b,"九轴航向    %s\n\n气压    %s\n\n车内    %s       车外    %s\n\n光照    %s       电源    %s",
        readings[0],readings[2],readings[3],readings[4],readings[5],readings[6]);
    if(detail==2)snprintf(b,sizeof b,"本次里程    %.2f km\n\n已保留轨迹    %u / %u 点\n\n位置上报    %s\n\n村界    %s\n\n地图缓存命中    %u 次",
        km,std::min(count,capacity),capacity,reporting?report:"关闭",villages?village:"关闭",hits.load());
    if(detail==3)snprintf(b,sizeof b,"累计驾驶    %02d:%02d:%02d       距 4 小时    %02d:%02d\n\n停车休息    %02d:%02d    /    20 分钟\n\n1 小时    首次提醒         2 小时    安排休息\n\n3 小时    注意休息         3 小时 50 分    尽快休息\n\n4 小时    请安全停车休息",
        drive/3600,drive/60%60,drive%60,std::max(0,14400-drive)/3600,std::max(0,14400-drive)/60%60,rest/60,rest%60);
    lv_label_set_text(detailText,b);
}
static void details(int mode){
    dismiss();detail=mode;
    panel=box(root,68,40,888,482);
    label(panel,36,34,mode==1?"车辆姿态与传感器":mode==2?"行程报告":"驾驶休息",0x46ebca);
    button(panel,692,20,162,"返回地图",[](lv_event_t*){dismiss();});
    detailText=label(panel,36,105,"");lv_obj_set_width(detailText,812);updateDetails();
}
static void settings();
static void edit(){
    dismiss();
    panel=box(root,0,0,1024,600);
    const char *names[]={"天地图 Key","上报服务根网址","访问令牌","设备编号"};
    char *values[]={cfg.key,cfg.url,cfg.token,cfg.device};
    int maxLen[]={64,191,159,48};
    for(int i=0;i<4;i++){
        label(panel,20,20+58*i,names[i]);
        auto a=fields[i]=lv_textarea_create(panel);
        lv_textarea_set_one_line(a,true);lv_obj_set_pos(a,204,8+58*i);lv_obj_set_size(a,788,50);
        lv_textarea_set_max_length(a,maxLen[i]);lv_textarea_set_password_mode(a,false);
        lv_textarea_set_text(a,values[i]);
        lv_obj_add_event_cb(a,[](lv_event_t *e){lv_keyboard_set_textarea(keyboard,(lv_obj_t*)lv_event_get_target(e));},LV_EVENT_CLICKED,nullptr);
    }
    hint=label(panel,20,250,"网址以 https:// 开头，不含 /api/batch",0x92bad9);
    button(panel,676,236,142,"取消",[](lv_event_t*){settings();});
    button(panel,838,236,150,"保存",[](lv_event_t*){
        auto prev=cfg;
        auto copy=[](auto &dst,int i){snprintf(dst,sizeof dst,"%s",lv_textarea_get_text(fields[i]));};
        copy(cfg.key,0);copy(cfg.url,1);copy(cfg.token,2);copy(cfg.device,3);
        auto len=strlen(cfg.url);while(len&&cfg.url[len-1]=='/')cfg.url[--len]=0;
        if(strspn(cfg.key,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-")!=strlen(cfg.key)
            ||((*cfg.url||cfg.on[5])&&!configured(cfg))){
            cfg=prev;lv_label_set_text(hint,"检查密钥、HTTPS 网址、令牌和英文设备编号");return;
        }
        if(!save()){cfg=prev;lv_label_set_text(hint,notice);return;}
        reporting=cfg.on[5]&&configured(cfg);
        if(reporting)start();
        if(strcmp(prev.url,cfg.url)||strcmp(prev.device,cfg.device))resetRange();
        reportAt=0;retry=0;settings();
    });
    keyboard=lv_keyboard_create(panel);lv_obj_set_size(keyboard,1024,302);
    lv_obj_align(keyboard,LV_ALIGN_BOTTOM_MID,0,0);lv_keyboard_set_textarea(keyboard,fields[0]);
}
static void more();
static lv_obj_t *quotaRows[6]{};

static void refreshQuota(){
    static const char *names[]={"矢量底图","矢量注记","影像底图","影像注记","地形底图","地形注记"};
    for(int i=0;i<6;i++){
        unsigned n=quota.calls[i];
        if(!*cfg.key||!dayNumber())lv_label_set_text_fmt(quotaRows[i],"%s     --",names[i]);
        else lv_label_set_text_fmt(quotaRows[i],"%s      %u 次       估剩 %u / 10000   %s",names[i],n,n>=10000?0:10000-n,now()<blocked[i]?"稍后重试":"");
    }
}
static void quotaView(){
    dismiss();quotaOpen=true;
    panel=box(root,180,8,814,544);
    label(panel,24,22,"天地图  /  本机今日请求与估算剩余量");
    button(panel,670,10,118,"返回",[](lv_event_t*){more();});
    for(int i=0;i<6;i++)quotaRows[i]=label(panel,32,92+i*56,"",i/2==cfg.style?0x45ebca:0xf5faff);
    label(panel,24,444,"北京时间零点重计，缓存命中不计次。",0x92bad9);
    label(panel,24,480,"不含其他设备。实际余额请以天地图控制台为准。",0x92bad9);
    refreshQuota();
}
static void more(){
    dismiss();
    panel=box(root,346,4,668,552);
    label(panel,24,18,"系统设置");
    button(panel,158,8,180,"API 剩余量",[](lv_event_t*){quotaView();});
    button(panel,354,8,170,"接口设置",[](lv_event_t*){edit();});
    button(panel,544,8,100,"返回",[](lv_event_t*){settings();});
    const char *items[]={"行驶上报","停车上报","地图注记","驾驶提醒"};
    for(int i=0;i<4;i++){
        label(panel,30,84+i*60,items[i]);
        const char *val=i==0?(options.interval==3?"3 秒":options.interval==30?"30 秒":"60 秒"):
            i==1?(options.stopped==30?"30 秒":"10 分钟"):(i==2?options.names:options.alerts)?"开启":"关闭";
        button(panel,355,72+i*60,288,val,[](lv_event_t *e){
            int k=(intptr_t)lv_event_get_user_data(e);
            auto old=options;
            if(k==0)options.interval=options.interval==3?30:options.interval==30?60:3;
            if(k==1)options.stopped=options.stopped==30?600:30;
            if(k==2)options.names=!options.names;
            if(k==3)options.alerts=!options.alerts;
            if(!saveOptions()){
#ifndef _WIN32
                portENTER_CRITICAL(&diagnostics::guard);
#endif
                options=old;
#ifndef _WIN32
                portEXIT_CRITICAL(&diagnostics::guard);
#endif
            }
            reportAt=0;retry=0;more();
        },i);
    }
    label(panel,26,385,"TF 诊断   /   本次开机累计",0x45ebca);
    auto stat=label(panel,26,424,"");
    lv_label_set_text_fmt(stat,"缓存命中 %u   写入 %u   读错 %u   写错 %u\n村界错误 %u    关缓存和村界可停用地图读卡",
        hits.load(),writes.load(),readErrors.load(),writeErrors.load(),villageErrors.load());
    label(panel,26,502,notice,0xffbf70);
}
static void trailDates(){
    dismiss();
    panel=box(root,0,0,1024,600);
    label(panel,28,19,"轨迹显示范围");
    const char *labels[]={"最近 3 天","最近 7 天","最近 30 天"};
    for(int k=0;k<3;k++){
        button(panel,28+218*k,72,204,labels[k],[](lv_event_t *e){
            Period v{};v.days=unsigned((intptr_t)lv_event_get_user_data(e));
            if(put("trailRange",&v,sizeof v)){period=v;resetRange();settings();}
            else lv_label_set_text(hint,"保存失败");
        },k==0?3:k==1?7:30);
    }
    button(panel,826,8,166,"返回",[](lv_event_t*){settings();});
    for(int k=0;k<2;k++){
        label(panel,28+355*k,168,k?"结束日期":"开始日期");
        auto a=fields[k]=lv_textarea_create(panel);
        lv_textarea_set_one_line(a,true);lv_obj_set_pos(a,142+355*k,152);lv_obj_set_size(a,214,58);
        lv_textarea_set_max_length(a,8);lv_textarea_set_accepted_chars(a,"0123456789");
        auto date=dayText(k?lastDay():firstDay());
        date.erase(std::remove(date.begin(),date.end(),'-'),date.end());
        lv_textarea_set_text(a,date.c_str());
        lv_obj_add_event_cb(a,[](lv_event_t *e){lv_keyboard_set_textarea(keyboard,(lv_obj_t*)lv_event_get_target(e));},LV_EVENT_CLICKED,nullptr);
    }
    hint=label(panel,28,242,"自定义日期按年月日输入，例如 20261221，含起止两天",0x92bad9);
    button(panel,746,158,246,"应用自定义日期",[](lv_event_t*){
        Period v{0,parseDay(lv_textarea_get_text(fields[0])),parseDay(lv_textarea_get_text(fields[1]))};
        if(!v.first||v.last<v.first){lv_label_set_text(hint,"日期无效，请检查年月日及先后顺序");return;}
        if(!put("trailRange",&v,sizeof v)){lv_label_set_text(hint,"保存失败");return;}
        period=v;resetRange();settings();
    });
    keyboard=lv_keyboard_create(panel);lv_keyboard_set_mode(keyboard,LV_KEYBOARD_MODE_NUMBER);
    lv_obj_set_size(keyboard,1024,302);lv_obj_align(keyboard,LV_ALIGN_BOTTOM_MID,0,0);
    lv_keyboard_set_textarea(keyboard,fields[0]);
}
static void settings(){
    dismiss();
    panel=box(root,420,4,596,544);
    label(panel,24,20,"地图设置");
    button(panel,286,8,194,"系统设置",[](lv_event_t*){more();});
    button(panel,496,8,76,"X",[](lv_event_t*){dismiss();});
    static const char *names[]={"自动缩放","轨迹记录","显示轨迹","村界查询","位置上报","日间模式","设为默认位置","地图缓存","定期检查更新"};
    for(int i=0;i<9;i++){
        label(panel,28,72+42*i,names[i]);
        if(i==2){
            auto l=button(panel,172,60+42*i,274,period.days==3?"最近 3 天":period.days==7?"最近 7 天":period.days==30?"最近 30 天":"自定义日期",[](lv_event_t*){trailDates();});
            lv_obj_set_height(lv_obj_get_parent(l),42);
        }
        auto sw=lv_switch_create(panel);lv_obj_set_size(sw,66,34);lv_obj_set_pos(sw,490,68+42*i);
        if(i==8?checkTileUpdates:i==7?options.cache:cfg.on[i+1])lv_obj_add_state(sw,LV_STATE_CHECKED);
        lv_obj_add_event_cb(sw,[](lv_event_t *e){
            int k=(intptr_t)lv_event_get_user_data(e);auto o=(lv_obj_t*)lv_event_get_target(e);
            bool on=lv_obj_has_state(o,LV_STATE_CHECKED);
            if(k==9){
                bool previous=checkTileUpdates;checkTileUpdates=on;
                if(!put("tileUpdates",&checkTileUpdates,sizeof checkTileUpdates))checkTileUpdates=previous;
                if(checkTileUpdates)lv_obj_add_state(o,LV_STATE_CHECKED);else lv_obj_remove_state(o,LV_STATE_CHECKED);
                lv_label_set_text(hint,checkTileUpdates?"余量足够时逐张比对，预留1000次":"更新检查关闭，仅缺图下载");
                return;
            }
            if(k==8){
                options.cache=on;
                if(!saveOptions())options.cache=!on;
                caching=options.cache;retry=0;for(auto &m:missing)m.until=0;
                if(options.cache)lv_obj_add_state(o,LV_STATE_CHECKED);else lv_obj_remove_state(o,LV_STATE_CHECKED);
                lv_label_set_text(hint,options.cache==on?(on?"按需读写缓存":"缓存关闭，村界查询单独控制"):notice);
                return;
            }
            auto prev=cfg;
            if(k==7&&on&&!fix.stamp)notice="等待有效定位";
            else if(k==5&&on&&!configured(cfg))notice="请先填写上报服务、设备编号和令牌";
            else{
                cfg.on[k]=on;
                if(k==7&&on){cfg.lat=fix.lat;cfg.lon=fix.lon;}
                if(save()){
                    if(k==1)manual=0;
                    if(k==2){sampling={};if(!on)flushTrack();}
                    if(k==4){villages=on;villageAt=0;strcpy(village,"--");}
                    if(k==5){reporting=on;if(on)start();reportAt=0;strcpy(report,"--");}
                }else cfg=prev;
            }
            if(cfg.on[k])lv_obj_add_state(o,LV_STATE_CHECKED);else lv_obj_remove_state(o,LV_STATE_CHECKED);
            lv_label_set_text(hint,notice);
        },LV_EVENT_VALUE_CHANGED,(void*)(intptr_t)(i+1));
    }
    hint=label(panel,24,502,notice,0x45e4c6);
}
static void change(int z){
    level=std::clamp(z,1,cfg.style==2?14:18);
    retry=0;
}
static void drawTrail(lv_event_t *e){
    if(!cfg.on[3]||!history||count+cloudCount<2)return;
    auto layer=lv_event_get_layer(e);
    lv_area_t area;lv_obj_get_coords(trail,&area);
    lv_draw_line_dsc_t d;lv_draw_line_dsc_init(&d);d.color=lv_color_hex(0x00c6ff);d.width=5;
    Point prev{};
    int cx=lround(centerX*world(level)),cy=lround(centerY*world(level));
    int shift=18-level;
    unsigned i=count>capacity?count-capacity:0,k=0;
    while(i<count||k<cloudCount){
        Point p=i<count?history[i/16%blocks].p[i%16]:Point{};
        bool remote=k<cloudCount&&(i==count||cloud[k].ts<p.ts);
        if(remote)p=cloud[k++];
        else {while(k<cloudCount&&cloud[k].ts==p.ts)++k;++i;}
        unsigned day=(uint64_t(p.ts)+28800)/86400;
        if(day<rangeStart||day>rangeEnd)continue;
        auto v=remote?Projection{p.lon,p.lat}:projected?projected[(i-1)%capacity]:project(p);
        int x=(v.x>>shift)-cx+512+area.x1;
        int y=(v.y>>shift)-cy+348+area.y1;
        d.p2.x=x;d.p2.y=y;
        if(!(x<area.x1&&d.p1.x<area.x1)&&!(x>area.x2&&d.p1.x>area.x2)&&
           !(y<area.y1&&d.p1.y<area.y1)&&!(y>area.y2&&d.p1.y>area.y2)&&
           (x!=d.p1.x||y!=d.p1.y)&&prev.ts&&p.ts>=prev.ts&&p.ts-prev.ts<=60&&abs(x-d.p1.x)<1800&&abs(y-d.p1.y)<1800)
            lv_draw_line(layer,&d);
        prev=p;d.p1=d.p2;
    }
}
static bool submit(Job &j){
#ifdef _WIN32
    if(!jobs||busy)return false;
    j.settings=cfg;j.opts=options;j.fix=fix;j.queuedAt=esp_timer_get_time();
    pending=std::async(std::launch::async,simulate,j);
    busy=true;
    return true;
#else
    if(!jobs[0])return false;
    // 瓦片类任务（kind 0）可分到任一空闲通道并行；其余任务（写盘/归档/历史/村名）独占执行。
    bool tile=(j.kind==0);
    int lane;
    if(tile){
        lane=laneFree();
        if(lane<0)return false;
    }else{
        if(!lanesIdle())return false;
        lane=0;
    }
    j.settings=cfg;j.opts=options;j.fix=fix;j.queuedAt=esp_timer_get_time();
    j.lane=static_cast<unsigned char>(lane);
    if(xQueueSend(jobs[lane],&j,0)!=pdTRUE)return false;
    laneMask|=1u<<lane;
    busy=true;
    if(tile){laneTileActive[lane]=true;laneTile[lane]=j.tile;}
    return true;
#endif
}
struct PendingTileWrite {Tile tile{};bool complete{};};
static PendingTileWrite tileWrites[64];
static bool cacheBatch;
struct CachePressure {
    bool holding{},blocked{};
    unsigned failures{};
    void observe(unsigned count,bool low){
        if(count>=64||low)holding=true;
        else if(count<=48)holding=false;
    }
    void written(bool ok){
        if(ok)failures=0;
        else if(++failures>=3)blocked=true;
    }
    bool paused()const{return holding||blocked;}
};
static CachePressure cachePressure;
static bool cacheWriteInFlight;
static int64_t lastMapGesture,lastUpdateCheck;
struct CacheWriteProgress {
    bool active{};
    const char *reason="空闲保存";
    unsigned total{},done{},failed{},saved{};
    int64_t micros{},started{},finished{};
};
static CacheWriteProgress cacheProgress;
static bool cacheDriving(){
    return movedThisBoot&&clockKnown&&!clockPark&&now()-lastMapGesture>=1000;
}
static bool cacheReserveLow(){
#ifdef _WIN32
    return false; // Windows has no P4 PSRAM pool.
#else
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<8*1024*1024+131072||
           heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<262144;
#endif
}
static unsigned tileWriteCount;
static bool drainTileWrite(const char *reason="空闲保存"){
    if(busy||!tileWriteCount||(caching&&cachePressure.blocked))return false;
    auto &entry=tileWrites[0];
    if(!caching){
        free(entry.tile.pixels);
    }else{
        Job write{};write.kind=5;write.tile=entry.tile;write.complete=entry.complete;
        if(!submit(write))return false;
        cacheWriteInFlight=true;
        if(!cacheProgress.active){
            cacheProgress={};cacheProgress.active=true;cacheProgress.reason=reason;
            cacheProgress.total=tileWriteCount;cacheProgress.started=now();
        }
    }
    for(unsigned i=1;i<tileWriteCount;i++)tileWrites[i-1]=tileWrites[i];
    tileWrites[--tileWriteCount]={};
    return true;
}
static void deferTileWrite(const Job &j){
    if(cachePressure.blocked)return;
    for(unsigned i=0;i<tileWriteCount;i++){
        auto &entry=tileWrites[i];
        if(entry.tile.x==j.tile.x&&entry.tile.y==j.tile.y&&entry.tile.z==j.tile.z&&entry.tile.style==j.tile.style){
            memcpy(entry.tile.pixels,j.tile.pixels,131072);entry.complete=j.complete;return;
        }
    }
    if(tileWriteCount==64&&!drainTileWrite("暂存已满")){writeErrors++;activity[Cache]=Failed;return;}
    if(cacheDriving()&&cacheReserveLow())cacheBatch=true;
    auto copy=(uint16_t*)ram(131072);
    if(!copy){writeErrors++;activity[Cache]=Failed;return;}
    memcpy(copy,j.tile.pixels,131072);
    auto &entry=tileWrites[tileWriteCount++];entry.tile=j.tile;entry.tile.pixels=copy;entry.complete=j.complete;
    if(cacheProgress.active)cacheProgress.total++;
    if(cacheDriving()&&(tileWriteCount>=64||cacheReserveLow()))cacheBatch=true;
    cachePressure.observe(tileWriteCount,cacheReserveLow());
}
static void reportTileMemory(){
    unsigned usedSlots=0;
    for(const auto &slot:slots)if(slot.tile.pixels)++usedSlots;
#ifdef _WIN32
    printf("[P4-MEM][Cruise] tiles=%u/32 tile_bytes=%zu pending=%u pending_bytes=%zu cache=%u hold=%u blocked=%u\n",
        usedSlots,size_t(usedSlots)*131072,tileWriteCount,size_t(tileWriteCount)*131072,
        unsigned(caching),unsigned(cachePressure.holding),unsigned(cachePressure.blocked));
#else
    printf("[P4-MEM][Cruise] tiles=%u/32 tile_bytes=%zu pending=%u pending_bytes=%zu cache=%u hold=%u blocked=%u guard=%u psram_free=%zu largest=%zu\n",
        usedSlots,size_t(usedSlots)*131072,tileWriteCount,size_t(tileWriteCount)*131072,
        unsigned(caching),unsigned(cachePressure.holding),unsigned(cachePressure.blocked),
        unsigned(cacheReserveLow()),heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT),
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
#endif
}
static void handleJob(Job &j){
    if(j.kind==5){
        cacheWriteInFlight=false;
        cachePressure.written(j.success[0]);
        if(j.tile.pixels){
            if(caching&&tileWriteCount<64){
                for(unsigned i=tileWriteCount;i>0;--i)tileWrites[i]=tileWrites[i-1];
                tileWrites[0]={j.tile,j.complete};++tileWriteCount;
            }else free(j.tile.pixels);
        }
        cacheProgress.done++;
        cacheProgress.micros+=j.writeMicros;
        if(j.success[0])cacheProgress.saved++;else cacheProgress.failed++;
        activity[Cache]=Idle;
        if(!tileWriteCount){
            cacheProgress.active=false;cacheProgress.finished=now();cacheBatch=false;
        }
        return;
    }
    if(j.kind==4){
        if(j.success[0]){
            spoolEnd.store(j.spoolWritten);
            diskTrip.store(j.diskTrip);diskId.store(j.diskId);
            if(j.spoolInit)spoolInitDone=true;
            if(j.spoolCount)spoolAt=now();
        }else if(j.spoolInit){spoolInitDone=false;}
        backupAt=now()+(j.success[0]?2000:60000);
        free(j.page);return;
    }
    if(j.kind==3){
        if(j.first==rangeStart&&j.last==rangeEnd&&!strcmp(j.settings.url,cfg.url)&&!strcmp(j.settings.device,cfg.device)){
            if(j.success[0]&&addPage(*j.page)){
                cursor=j.page->cursor;snapshot=j.page->more?j.page->snapshot:0;
                syncAt=now()+(j.page->more?750:60000);
            }else syncAt=now()+30000;
        }
        free(j.page);return;
    }
    if(j.kind==1){if(reporting&&fix.stamp&&!strcmp(cfg.url,j.settings.url))strcpy(report,j.result);return;}
    if(j.kind==2){
        if(!strcmp(j.result,"TF 忙"))villageAt=now()+1500;
        if(villages&&fix.stamp&&fabs(j.fix.lat-fix.lat)+fabs(j.fix.lon-fix.lon)<.003)strcpy(village,j.result);
        else strcpy(village,"--");
        return;
    }
    account(j);
    if(j.refresh&&!j.complete){
        free(j.tile.pixels);
        for(auto &slot:slots)if(slot.tile.x==j.tile.x&&slot.tile.y==j.tile.y&&slot.tile.z==j.tile.z&&slot.tile.style==j.tile.style)
            slot.labelsAt=now()+60000;
        return;
    }
    if(j.tile.z!=level||j.tile.style!=cfg.style+3*int(options.names)||strcmp(j.settings.key,cfg.key)){
        free(j.tile.pixels);return;
    }
    if(!j.tile.pixels){
        if(j.online)failedTiles[failedCursor++%32]={j.tile,now()+10000};
        if(!j.online)missing[cursorMiss++%32]={j.tile,now()+60000};
        if(j.online)mapState=*j.result?j.result:"瓦片内存不足";
        return;
    }
    auto selected=std::min_element(slots,slots+32,[](auto &a,auto &b){
        bool av=a.view&&!lv_obj_has_flag(a.view,LV_OBJ_FLAG_HIDDEN);
        bool bv=b.view&&!lv_obj_has_flag(b.view,LV_OBJ_FLAG_HIDDEN);
        return av!=bv?!av:a.used<b.used;
    });
    for(auto &slot:slots)if(slot.tile.pixels&&slot.tile.x==j.tile.x&&slot.tile.y==j.tile.y&&
        slot.tile.z==j.tile.z&&slot.tile.style==j.tile.style)selected=&slot;
    auto &s=*selected;
    if(s.view&&lv_obj_is_valid(s.view))lv_obj_delete(s.view);
    if(s.tile.pixels){
#if LV_CACHE_DEF_SIZE > 0
        lv_image_cache_drop(&s.img);
#endif
        free(s.tile.pixels);
    }
    s={};s.tile=j.tile;s.used=now();
    s.labelled=!j.opts.names||j.complete;
    s.checked=j.checked;
    s.labelsAt=j.labelsOnly&&!j.success[1]?now()+10000:now();
    auto &img=s.img;
    img.header.magic=LV_IMAGE_HEADER_MAGIC;img.header.cf=LV_COLOR_FORMAT_RGB565;
    img.header.w=256;img.header.h=256;img.header.stride=512;
    img.data_size=131072;img.data=(uint8_t*)s.tile.pixels;
    if(j.cacheSave)deferTileWrite(j);
    reportTileMemory();
    if(j.online&&j.attempt[1]&&!j.success[1])mapState=std::string("注记 ")+j.result;
    else mapState.clear();
}
static void result(){
#ifdef _WIN32
    Job j{};
    if(!busy||pending.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
    j=pending.get();
    busy=false;
    handleJob(j);
#else
    if(!done)return;
    Job j{};
    while(xQueueReceive(done,&j,0)){
        unsigned lane=j.lane<kTileLanes?j.lane:0;
        if(j.kind==0)laneTileActive[lane]=false;
        laneMask&=~(1u<<lane);
        handleJob(j);
    }
    busy=laneMask!=0;
#endif
}

struct AutoZoom {
    double average{};
    int target=15,pending=15;
    int64_t sampled=-1,since{},changed{},stopped=-1;
    int update(int64_t t,double speed,int initial){
        if(!std::isfinite(speed)||speed<0){
            sampled=-1;pending=target;since=t;stopped=-1;return target==15?14:target;
        }
        if(sampled<0||t-sampled>10000){
            average=speed;sampled=t;target=pending=std::clamp(initial,14,17);since=t;changed=t;
        }
        int64_t dt=std::max<int64_t>(0,t-sampled);sampled=t;
        average+=(speed-average)*double(dt)/(30000.+dt);
        if(speed<1){if(stopped<0)stopped=t;}else stopped=-1;
        int next=target;
        if(stopped>=0&&t-stopped>=60000)next=17;
        else if(target==17){if(average>=5)next=16;}
        else{
            // Keep speed smoothing and hysteresis; the former Z15 band displays Z14.
            while(next>14&&average>(next==16?35:60))next--;
            while(next<16&&average<(next==14?50:25))next++;
        }
        if(next!=pending){pending=next;since=t;}
        if(next!=target&&t-since>=20000&&t-changed>=60000){
            target=next;changed=t;
        }
        return target==15?14:target;
    }
};
static AutoZoom autoZoom;
struct AutoZoomWriteGuard {
    bool loading{};
    int64_t started{};
    void begin(int64_t t){loading=true;started=t;}
    void observe(bool baseMissing,bool namesMissing,int64_t gesture){
        if(gesture>started||(!baseMissing&&!namesMissing))loading=false;
    }
    bool permits(unsigned queued,bool reserveLow)const{
        return !loading||queued>=64||reserveLow;
    }
};
static AutoZoomWriteGuard autoZoomWrites;
static bool networkReady;
static int64_t settleUntil;
static void render(bool net){
    CruiseTimed timer(aggRender);
    networkReady=net;
    bool positioned=fix.stamp||cfg.on[7];
    int layer=cfg.style*2;
    bool allowed=net&&*cfg.key&&now()>=blocked[layer];
    if(follow&&positioned){
        centerX=px(fix.stamp?fix.lon:cfg.lon,0)/256.;
        centerY=py(fix.stamp?fix.lat:cfg.lat,0)/256.;
    }
    auto t=now();
    int automatic=autoZoom.update(t,cfg.on[1]?fix.speed:-1,level);
    if(cfg.on[1]&&fix.speed>=0&&t>manual&&level!=std::min(automatic,cfg.style==2?14:18)){
        change(automatic);autoZoomWrites.begin(t);
    }
    if(lastMapGesture>autoZoomWrites.started)autoZoomWrites.loading=false;
    double w=world(level);
    int left=lround(centerX*w)-512,top=lround(centerY*w)-348;
    Job j{};int best=INT_MAX;
    for(auto &s:slots){
        if(!s.tile.pixels)continue;
        auto &a=s.tile;
        int x=a.x*256-left,y=a.y*256-top;
        bool show=positioned&&a.z==level&&a.style==cfg.style+3*int(options.names)&&x> -256&&x<1024&&y> -256&&y<600;
        if(show){
            if(!s.view){s.view=lv_image_create(base);lv_image_set_src(s.view,&s.img);lv_obj_remove_flag(s.view,LV_OBJ_FLAG_CLICKABLE);}
            s.used=t;lv_obj_set_pos(s.view,x,y);
            lv_obj_set_style_image_recolor(s.view,lv_color_hex(0x051729),0);
            lv_obj_set_style_image_recolor_opa(s.view,cfg.on[6]?0:108,0);
        }
        if(s.view)visible(s.view,show);
    }
    // Keep at least one queue entry free before accepting another downloaded tile.
    bool drivingCache=cacheDriving();
    bool wasHolding=cachePressure.holding;
    if(!caching)cachePressure={};
    else cachePressure.observe(tileWriteCount,cacheReserveLow());
    if(wasHolding&&!cachePressure.holding)cacheBatch=false;
    if(lanesIdle()&&tileWriteCount){
        if(!caching){while(tileWriteCount)drainTileWrite();cacheBatch=false;cacheProgress.active=false;}
        else if(cachePressure.holding&&!cachePressure.blocked){
            cacheBatch=true;
            drainTileWrite(cacheReserveLow()?"内存保护":"暂存已满");
        }else if(drivingCache){
            if(tileWriteCount>=64||cacheReserveLow())cacheBatch=true;
            if(cacheBatch&&autoZoomWrites.permits(tileWriteCount,cacheReserveLow()))drainTileWrite(tileWriteCount>=64?"暂存已满":"内存保护");
        }else if(autoZoomWrites.permits(tileWriteCount,cacheReserveLow())&&
                 (tileWriteCount>=64||cacheReserveLow()||
                  (t-lastMapGesture<1000&&tileWriteCount>=7)))drainTileWrite(tileWriteCount>=64?"暂存已满":cacheReserveLow()?"内存保护":"拖图保护");
    }
    if(positioned&&(caching||allowed)&&!lanesFull()&&!cachePressure.paused()&&t>=settleUntil&&t>=retry){
        j.online=allowed;j.day=quota.day;j.skipNames=false;j.baseOnly=true;
        int style=cfg.style+3*int(options.names);
        auto find=[&](int x,int y)->Slot*{
            for(auto &slot:slots)if(slot.tile.pixels&&slot.tile.x==x&&slot.tile.y==y&&
                slot.tile.z==level&&slot.tile.style==cfg.style+3*int(options.names))return &slot;
            return nullptr;
        };
        auto failed=[&](int x,int y,bool online){
            for(auto &m:(online?failedTiles:missing))if(t<m.until&&m.tile.x==x&&m.tile.y==y&&
                m.tile.z==level&&m.tile.style==cfg.style+3*int(options.names))return true;
            return false;
        };
        bool visibleMissing=false,labelsMissing=false;
        for(int x=std::max(0,left/256);x<(1<<level)&&x*256<left+1024;x++)
        for(int y=std::max(0,top/256);y<(1<<level)&&y*256<top+600;y++){
            if(auto slot=find(x,y)){
                if(options.names&&!slot->labelled)labelsMissing=true;
                continue;
            }
            visibleMissing=true;
            if(tileInflight(x,y,level,style))continue;
            int d=abs(x*256-left-384)+abs(y*256-top-220);
            if(!failed(x,y,allowed)&&d<best){j.tile={x,y,level,cfg.style+3*int(options.names),nullptr};best=d;}
        }
        autoZoomWrites.observe(visibleMissing,labelsMissing,lastMapGesture);
        if(best==INT_MAX&&!visibleMissing){
            bool driving=follow&&fix.stamp&&fix.speed>=7.2&&fix.course>=0&&fix.course<360&&t-lastMapGesture>=2000;
            if(driving){
                double angle=fix.course*3.141592653589793/180;
                int dx=abs(sin(angle))>=.382?(sin(angle)>0?1:-1):0;
                int dy=abs(cos(angle))>=.382?(cos(angle)>0?-1:1):0;
                int minX=std::max(0,left/256),maxX=std::min((1<<level)-1,(left+1023)/256);
                int minY=std::max(0,top/256),maxY=std::min((1<<level)-1,(top+599)/256);
                // Read ahead from TF only. Network requests stay within the visible viewport.
                for(int pass=0;pass<1&&best==INT_MAX;pass++){
                    if(pass==0&&!caching)continue;
                    if(pass==1&&!allowed)continue;
                    for(int depth=1;depth<=(pass==0?2:1)&&best==INT_MAX;depth++)
                    for(int cross=-2;cross<=2;cross++){
                        int x=dx?(dx>0?maxX+depth:minX-depth):(minX+maxX)/2+cross;
                        int y=dy?(dy>0?maxY+depth:minY-depth):(minY+maxY)/2+cross;
                        if(x<0||y<0||x>=(1<<level)||y>=(1<<level)||find(x,y)||failed(x,y,pass==1)||
                           tileInflight(x,y,level,style))continue;
                        int distance=abs(x*256-left-384)+abs(y*256-top-220);
                        if(distance<best){j.tile={x,y,level,cfg.style+3*int(options.names),nullptr};
                            j.diskOnly=pass==0;j.online=pass==1;best=distance;}
                    }
                }
            }
            if(best==INT_MAX&&options.names&&allowed&&t>=blocked[layer+1]&&t-lastMapGesture>=350){
                for(auto &slot:slots){
                    auto &tile=slot.tile;
                    bool shown=slot.view&&!lv_obj_has_flag(slot.view,LV_OBJ_FLAG_HIDDEN);
                    if(!shown||slot.labelled||t<slot.labelsAt||
                       tileInflight(tile.x,tile.y,tile.z,tile.style))continue;
                    auto copy=(uint16_t*)ram(131072);
                    if(!copy)break;
                    memcpy(copy,tile.pixels,131072);j.tile=tile;j.tile.pixels=copy;
                    j.labelsOnly=true;j.baseOnly=false;j.online=true;j.diskOnly=false;best=0;break;
                }
            }
        }
        if(best==INT_MAX&&!visibleMissing&&checkTileUpdates&&caching&&allowed&&
           t-lastMapGesture>=2000&&t-lastUpdateCheck>=3000&&updateBudget()>=1002){
            uint32_t utc=uint32_t(time(nullptr));
            for(auto &slot:slots){
                bool shown=slot.view&&!lv_obj_has_flag(slot.view,LV_OBJ_FLAG_HIDDEN);
                if(!shown||!slot.labelled||t<slot.labelsAt||utc<1700000000||
                   tileInflight(slot.tile.x,slot.tile.y,slot.tile.z,slot.tile.style)||
                   (slot.checked&&utc>=slot.checked&&utc-slot.checked<7*86400))continue;
                j.tile=slot.tile;j.tile.pixels=nullptr;j.refresh=true;j.baseOnly=false;
                j.labelsOnly=false;j.diskOnly=false;j.online=true;best=0;lastUpdateCheck=t;break;
            }
        }
        if(best<INT_MAX){
            if(!submit(j)&&j.labelsOnly)free(j.tile.pixels);
        }else if(!visibleMissing&&!labelsMissing&&t-lastMapGesture>=1000&&!drivingCache)drainTileWrite();
    }
    visible(trail,positioned);lv_obj_invalidate(trail);
    visible(mark,fix.stamp);
    if(fix.stamp)lv_obj_set_pos(mark,lround(px(fix.lon,level))-left-48,lround(py(fix.lat,level))-top-72);
    updateVehicle();
    lv_label_set_text_fmt(zoom,"Z%d",level);
    static const char *styles[]={"矢量","影像","地形"};
    lv_label_set_text(style,styles[cfg.style]);
    if(fix.speed<0)lv_label_set_text(speed,"--");else lv_label_set_text_fmt(speed,"%d",(int)lround(fix.speed));
    lv_obj_align(speed,LV_ALIGN_TOP_MID,0,32);
    lv_arc_set_value(gauge,fix.speed>0?int(lround(fix.speed)):0);
    static const char *dir[]={"北","东北","东","东南","南","西南","西","西北"};
    if(fix.course<0)lv_label_set_text(bearing,"--");
    else lv_label_set_text_fmt(bearing,"%s  %03d°",dir[int((fix.course+22.5)/45)%8],int(lround(fix.course))%360);
    lv_obj_center(bearing);
    lv_label_set_text(compassText,lv_label_get_text(bearing));
    lv_obj_invalidate(dial);
    if(altitudeOk)lv_label_set_text_fmt(altitudeLabel,"海拔 %.1f m",altitudeM);
    else lv_label_set_text(altitudeLabel,"海拔 --");
    lv_obj_center(altitudeLabel);
    char dist[64];snprintf(dist,sizeof dist,"%.1f km     海拔 --",km);lv_label_set_text(tripText,dist);
    updateDetails();
    // Keep this badge for address text only, with no coordinates or task status.
    const char *text=cfg.on[4]?village:"";
    static const char *unavailable[]={"--","TF 忙","村界 --","村界包打不开","村界索引或数据异常","村界索引打不开","未匹配村界","村界内存不足"};
    for(auto value:unavailable)if(!strcmp(text,value)){text="";break;}
    lv_label_set_text(address,text);
    visible(lv_obj_get_parent(address),*text);
    showDrive();
}
static lv_obj_t *toolsLayer,*menuHandle,*toast,*toastText;
static int64_t hideToolsAt,hideToastAt,nextNotice[ActivityCount];
static int showing=-1;
static bool lastMenuParked;
static void showTools(bool on){
    visible(toolsLayer,on);
    hideToolsAt=on&&!parkedForMenu?now()+6500:0;
    if(zoom)lv_obj_set_x(lv_obj_get_parent(zoom),on?834:934);
    if(menuHandle)lv_obj_set_ext_click_area(menuHandle,on?0:16);
}
static void updateNotices(int64_t t){
    if(parkedForMenu!=lastMenuParked){
        lastMenuParked=parkedForMenu;showTools(parkedForMenu);
    }
    if(hideToolsAt&&(t>=hideToolsAt||(movingConfirmed&&!parkedForMenu)))showTools(false);
    static const char *messages[][3]={
        {"TF 正在备份轨迹","TF 轨迹已备份","TF 轨迹备份失败"},
        {"TF 正在写入地图瓦片","TF 地图瓦片已缓存","TF 地图缓存失败"}
    };
    if(showing>=0&&t>=hideToastAt){visible(toast,false);showing=-1;}
    int cacheMode=cachePressure.blocked?3:cacheProgress.active?(cacheWriteInFlight?1:2):cachePressure.holding?4:0;
    static int priorCacheMode=-1;
    static int64_t cacheNoticeUntil;
    if(cacheMode!=priorCacheMode){priorCacheMode=cacheMode;cacheNoticeUntil=t+3000;}
    if(cacheMode==1||((cacheMode==2||cacheMode==3||cacheMode==4)&&t<cacheNoticeUntil)||
       (!cacheProgress.active&&cacheProgress.finished&&t-cacheProgress.finished<3000)){
        char text[180];
        double seconds=std::max<int64_t>(1,cacheProgress.micros)/1000000.;
        double rate=cacheProgress.saved*.125/seconds;
        if(cacheMode==3)
            snprintf(text,sizeof text,"TF 保存失败 · 重进地图重试");
        else if(cacheMode==4)
            snprintf(text,sizeof text,"内存保护 · 暂停加载新瓦片");
        else if(cacheMode==2)
            snprintf(text,sizeof text,"TF 等待保存 · 优先加载地图");
        else if(cacheMode==1)
            snprintf(text,sizeof text,"TF 正在保存·%s %.1f/%.1fM %.1fM/s",
                cacheProgress.reason,cacheProgress.saved*.125,cacheProgress.total*.125,rate);
        else if(cacheProgress.failed)
            snprintf(text,sizeof text,"TF %s 失败 %u 次，已存 %.2f MiB",cacheProgress.reason,cacheProgress.failed,cacheProgress.saved*.125);
        else snprintf(text,sizeof text,"TF 已存 %.2f MiB %.1f 秒 %.2f MiB/s",
                cacheProgress.saved*.125,(cacheProgress.finished-cacheProgress.started)/1000.,rate);
        lv_label_set_text(toastText,text);lv_obj_center(toastText);
        lv_obj_set_style_text_color(toastText,lv_color_hex(cacheProgress.failed?0xffac57:0x45ebca),0);
        visible(toast,true);showing=Cache;hideToastAt=t+100;return;
    }
    for(int i=0;i<ActivityCount;i++){
        int phase=activity[i].load();
        if(!phase)continue;
        if(showing!=i&&t<nextNotice[i]&&phase!=Failed){
            if(phase!=Running)activity[i].compare_exchange_strong(phase,Idle);
            continue;
        }
        if(showing>=0&&showing!=i&&phase!=Failed)continue;
        if(phase!=Running&&!activity[i].compare_exchange_strong(phase,Idle))continue;
        if(i==Backup){
            char text[120];snprintf(text,sizeof text,"%s · %s",messages[i][phase-1],backupReason);
            lv_label_set_text(toastText,text);
        }else lv_label_set_text(toastText,messages[i][phase-1]);
        lv_obj_set_style_text_color(toastText,lv_color_hex(phase==Failed?0xffac57:phase==Running?0x5acaff:0x45ebca),0);
        visible(toast,true);showing=i;
        hideToastAt=t+(phase==Failed?3000:1500);
        nextNotice[i]=t+12000;
        return;
    }
}
static bool pendingRelease;
static void releaseMapCache(){
    if(busy){pendingRelease=true;return;}
    pendingRelease=false;
    size_t freed=0;
    for(auto &s:slots){
        if(s.tile.pixels){
#if LV_CACHE_DEF_SIZE > 0
            lv_image_cache_drop(&s.img);
#endif
            free(s.tile.pixels);freed+=131072;
        }
        s=Slot{};
    }
    for(unsigned i=0;i<tileWriteCount;i++){
        if(tileWrites[i].tile.pixels){free(tileWrites[i].tile.pixels);freed+=131072;}
        tileWrites[i]={};
    }
    tileWriteCount=0;
    if(cloud){free(cloud);freed+=size_t(cloudLimit)*sizeof(Point);cloud=nullptr;}
    cloudLimit=0;resetRange();
    cacheWriteInFlight=false;cacheBatch=false;cacheProgress={};
    printf("[P4-DIAG][map] action=release freed_bytes=%zu\n",freed);
}
static void tick(lv_timer_t*){
    CruiseTimed timer(aggTick);
    static int64_t diagAt;
#ifndef _WIN32
    if(exitRequested){exitRequested=false;if(closeRequest)closeRequest();return;}
#endif
    {auto t=now();if(t>=diagAt){diagAt=t+5000;reportCruiseDiag();}}
    resetQuota();result();sample();
    if(pendingRelease&&!busy)releaseMapCache();
    if(!root&&!busy)drainTileWrite("退出地图");
    auto t=now();
#ifdef _WIN32
    time_t utc=time(nullptr);
    bool wifi=true,synced=true;
#else
    wifi_ap_record_t info{};
    bool wifi=esp_wifi_sta_get_ap_info(&info)==ESP_OK;
    time_t utc=time(nullptr);
    bool synced=utc>1700000000;
    if(wifi&&!synced&&!esp_sntp_enabled()){
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        esp_sntp_setservername(0,"ntp.aliyun.com");esp_sntp_init();
    }
#endif
    bool net=wifi&&synced;
    static Job update; // UI timer owns this scratch job. Queues copy it by value.
#ifndef _WIN32
    if(receipts&&xQueueReceive(receipts,&update,0)&&reporting&&!strcmp(cfg.url,update.settings.url)&&!strcmp(cfg.token,update.settings.token)&&!strcmp(cfg.device,update.settings.device))
    {
        parkingPause.acknowledge(update.parkingEpoch,update.success[0],update.skipNames);
        strcpy(report,update.result);
        if(update.followKnown&&followTrack.load()!=update.follow){
            followTrack=update.follow;reportAt=0;
        }
        if(update.online&&update.success[0]&&(update.skipNames||(parkingPause.parked&&!parkingPause.acknowledged)))reportAt=std::min<int64_t>(reportAt,t+1500);
        else if(update.online&&!update.success[0])reportAt=std::min<int64_t>(reportAt,t+3000);
        // 已确认游标写入 NVS：重启后从 TF 池继续补传未确认点。
        static long long savedTrip=-1;static uint32_t savedId;
        if(savedTrip<0){savedTrip=spoolAckTrip.load();savedId=spoolAckId.load();}
        if(update.ringAck&&(update.ackTrip!=savedTrip||update.ackId!=savedId)){
            SpoolAck a{spoolAckMagic,update.ackTrip,update.ackId};
            if(put("spoolAck",&a,sizeof a)){savedTrip=update.ackTrip;savedId=update.ackId;}
        }
    }
#endif
    static bool lastNet=false,parked=false,located=false;
    bool stop=parkingPause.parked;
    if(net!=lastNet||stop!=parked||located!=bool(fix.stamp))reportAt=0;
    lastNet=net;parked=stop;located=bool(fix.stamp);
    static Config reportOwner{};static bool reportOwnerReady=false;
    if(strcmp(reportOwner.url,cfg.url)||strcmp(reportOwner.token,cfg.token)||strcmp(reportOwner.device,cfg.device)){
        reportOwner=cfg;parkingPause.acknowledged=false;++parkingPause.epoch;reportAt=0;
        if(reportOwnerReady){
            reportReset();
            spoolAckTrip.store(0);spoolAckId.store(0);
            diskTrip.store(0);diskId.store(0);spoolEnd.store(0);spoolInitDone=false;spoolReset=true;
            SpoolAck zero{spoolAckMagic,0,0};put("spoolAck",&zero,sizeof zero);
        }
        reportOwnerReady=true;
    }
    if(reporting&&(fix.stamp||stop||reportCount()>0)&&(!parkingPause.acknowledged||reportCount()>0)&&synced&&t>=reportAt){
#ifdef _WIN32
        strcpy(report,"模拟不上传");
#else
        update.success[0]=false;update.skipNames=false;update.follow=false;update.followKnown=false;update.kind=0;update.page=nullptr;update.settings=cfg;update.fix=stop?parkingPause.finalFix:fix;update.online=net;
        update.parkingEpoch=stop?parkingPause.epoch:0;update.fixTimeMs=stop?parkingPause.timeMs:0;
        if(!uploads)strcpy(report,"上报启动失败");
        else xQueueOverwrite(uploads,&update);
#endif
        // 网页追踪时沿用原间隔（回执会把 reportAt 压到 1.5 秒快报）；未追踪时行驶上报放宽到 60 秒。
        reportAt=t+1000*(stop?options.stopped:(followTrack.load()?options.interval:60));
    }
    if(rangeStart!=firstDay()||rangeEnd!=lastDay())resetRange();
    if(!busy&&reporting&&t>=backupAt){
        auto &a=update;a.success[0]=false;a.kind=4;a.page=nullptr;a.spoolInit=false;a.spoolCompact=false;a.spoolCount=0;
        long long dTrip=diskTrip.load();uint32_t dId=diskId.load();
        a.ackTrip=spoolAckTrip.load();a.ackId=spoolAckId.load();a.diskTrip=dTrip;a.diskId=dId;
        if(!spoolInitDone){
            a.spoolInit=true;a.spoolCompact=spoolReset;spoolReset=false;
            backupReason="轨迹池初始化";
            if(!submit(a)){a.spoolInit=false;spoolReset=true;}
        }else{
            unsigned pending=reportUnpersisted(nullptr,0,dTrip,dId,a.ackTrip,a.ackId);
            bool allAcked=!reportAfter(dTrip,dId,a.ackTrip,a.ackId);
            if((pending&&(pending>=spoolBatch||sampling.stopped||t-spoolAt>=30000))||
               (pending==0&&allAcked&&spoolEnd.load()>sizeof(SpoolHeader))){
                if(pending){
                    a.page=(Page*)ram(sizeof(Page));
                    if(a.page){
                        a.spoolCount=reportUnpersisted((ReportPoint*)a.page->points,std::min(pending,spoolBatch),dTrip,dId,a.ackTrip,a.ackId);
                        a.page->size=0;
                    }
                }
                if(pending&&!a.page){backupAt=t+60000;}
                else{
                    backupReason=pending?(sampling.stopped?"停车收尾":"轨迹点落盘"):"轨迹池回收";
                    if(!submit(a)&&a.page)free(a.page);
                }
            }
        }
    }
    if(!busy&&fix.stamp&&villages&&t>=villageAt){
        update.kind=2;update.page=nullptr;if(submit(update))villageAt=t+30000;
    }
    if(!root||!lv_obj_is_valid(root))return;
    updateNotices(t);
    if(!busy&&!cachePressure.paused()&&cfg.on[3]&&net&&configured(cfg)&&t>=syncAt){
        auto &a=update;a.success[0]=false;a.kind=3;a.first=rangeStart;a.last=rangeEnd;
        a.page=(Page*)ram(sizeof(Page));
        if(a.page){
            a.page->size=0;a.page->cursor=cursor;a.page->snapshot=snapshot;
            if(!submit(a))free(a.page);
        }
    }
    char clock[12]="--:--",signal[16]="--";
    char dmaText[24]="DMA --",flashText[24]="Flash --",tfText[24]="TF --",gpsText[24]="GPS --";
    int ramPercent=0;
    char mem[24]="--";
#ifdef _WIN32
    struct tm local{};localtime_s(&local,&utc);strftime(clock,sizeof clock,"%H:%M",&local);
    MEMORYSTATUSEX m{};m.dwLength=sizeof m;GlobalMemoryStatusEx(&m);
    ramPercent=m.dwMemoryLoad;
    if(fix.stamp)strcpy(gpsText,"模拟 GPS");
#else
    if(synced){utc+=28800;struct tm local{};gmtime_r(&utc,&local);strftime(clock,sizeof clock,"%H:%M",&local);}
    if(wifi)snprintf(signal,sizeof signal,"%d",info.rssi);
    auto usage=[](uint32_t caps){
        auto total=heap_caps_get_total_size(caps);
        return total?int((total-heap_caps_get_free_size(caps))*100ULL/total):-1;
    };
    int used=usage(MALLOC_CAP_SPIRAM);
    ramPercent=usage(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if(used>=0)snprintf(mem,sizeof mem,"%d%%",used);
    int dmaPercent=usage(MALLOC_CAP_DMA);
    if(dmaPercent>=0)snprintf(dmaText,sizeof dmaText,"DMA %d%%",dmaPercent);
    if(fix.stamp)snprintf(gpsText,sizeof gpsText,"GPS %d",satCount);
    static int64_t storageAt,tfRetryAt;
    if(t>=storageAt){
        storageAt=t+5000;
        size_t totalBytes=0,usedBytes=0;
        if(esp_spiffs_info("storage",&totalBytes,&usedBytes)==ESP_OK&&usedBytes<=totalBytes&&totalBytes){
            int pct=int(usedBytes*100ULL/totalBytes);
            snprintf(flashText,sizeof flashText,"Flash %d%%",pct);
        }else strcpy(flashText,"Flash --");
        uint64_t tfTotal=0,tfFree=0;
        if(t>=tfRetryAt){
            if(board_sdcard_mount()==ESP_OK&&esp_vfs_fat_info(BOARD_SD_MOUNT_POINT,&tfTotal,&tfFree)==ESP_OK&&tfTotal){
                double freePct=double(tfFree)*100.0/double(tfTotal);
                snprintf(tfText,sizeof tfText,"TF %.3f%%",freePct);
            }else{tfRetryAt=t+30000;strcpy(tfText,"TF --");}
        }
    }
#endif
    lv_label_set_text_fmt(hud,"%s  %s  %s  RAM %d%%  PSRAM %s  %s  %s  %s  Wi-Fi %s",
        clock,gpsText,
        cfg.on[2]?(!history||writeFault?"记录失败":!fix.stamp||fix.speed<0?"记录 --":sampling.stopped?"已停车":"记录中"):"记录关",
        ramPercent,mem,dmaText,flashText,tfText,signal);
    // TF 读写指示灯：400ms 内有读=绿、有写=橙、否则熄灭
    if(cardLed){
        uint32_t color=0x2a4058;int opa=40;
#ifndef _WIN32
        int64_t readAt=cardReadAt.load(),writeAt=cardWriteAt.load();
        int64_t ioAt=p4CardIoAt;
        if(ioAt>0)(p4CardIoWrite?writeAt:readAt)=std::max(std::max(readAt,writeAt),ioAt);
        if(t-readAt<=400){color=0x45ebca;opa=255;}
        else if(t-writeAt<=400){color=0xffac57;opa=255;}
#endif
        lv_obj_set_style_bg_color(cardLed,lv_color_hex(color),0);
        lv_obj_set_style_bg_opa(cardLed,opa,0);
    }
    if(quotaOpen&&panel)refreshQuota();
    // 拖动地图后，车辆一旦开始移动即恢复跟随当前位置；手势后 2 秒内不拉回，避免拖动被立即弹回。
    if(!follow&&movingConfirmed&&fix.stamp&&t-lastMapGesture>=2000){
        follow=true;manual=0;
        printf("[P4-DIAG][map] action=follow_auto speed=%.1f\n",fix.speed);
    }
    render(net);
}
static void start(){
    load();
    static bool rangesLoaded=false;
    if(!rangesLoaded){
        rangesLoaded=true;
        Period saved;
        if(get("trailRange",&saved,sizeof saved)&&(saved.days==3||saved.days==7||saved.days==30||
            (!saved.days&&saved.first>=18000&&saved.last>=saved.first&&saved.last<48000)))period=saved;
        SpoolAck ack{};
        if(get("spoolAck",&ack,sizeof ack)&&ack.magic==spoolAckMagic){spoolAckTrip.store(ack.trip);spoolAckId.store(ack.id);}
        resetRange();
    }
    villages=cfg.on[4];reporting=cfg.on[5]&&configured(cfg);
    caching=options.cache;
#ifndef _WIN32
    if(reporting&&!uploads){
        uploads=xQueueCreate(1,sizeof(Job));receipts=xQueueCreate(1,sizeof(Job));
        // 任务栈放 PSRAM，给 SDIO/内部 DMA 留出连续块；上报线程只做网络发送，不写 Flash。
        if(!uploads||!receipts||xTaskCreatePinnedToCoreWithCaps(uploadWorker,"cruise_report",14336,nullptr,3,nullptr,tskNO_AFFINITY,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS){
            if(uploads)vQueueDelete(uploads);
            if(receipts)vQueueDelete(receipts);
            uploads=receipts=nullptr;
        }
    }
    diagnostics::tracking=true;diagnostics::start();
    if(!jobs[0]){
        jobs[0]=xQueueCreate(2,sizeof(Job));done=xQueueCreate(kTileLanes*2,sizeof(Job));
        // 任务栈放 PSRAM；worker 只做 HTTP、解码和 SD 卡读写，NVS 写入仍由界面定时器线程完成。
        // 双通道：两个 worker 各自一条 job 队列与一条 HTTPS 连接，下载完成后各自关闭连接归还缓冲。
        bool ok=jobs[0]&&done;
        mapLanes=0;
        if(ok){
            for(unsigned lane=0;lane<kTileLanes;lane++){
                if(lane>0)jobs[lane]=xQueueCreate(2,sizeof(Job));
                const char *name=lane?"cruise_io1":"cruise_io";
                if(!jobs[lane]||xTaskCreatePinnedToCoreWithCaps(worker,name,14336,(void*)(intptr_t)lane,2,nullptr,
                        tskNO_AFFINITY,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS)break;
                mapLanes=lane+1;
            }
            ok=mapLanes>0;
            for(unsigned lane=mapLanes;lane<kTileLanes;lane++)
                if(jobs[lane]){vQueueDelete(jobs[lane]);jobs[lane]=nullptr;}
        }
        if(!ok){
            for(unsigned lane=0;lane<kTileLanes;lane++)if(jobs[lane]){vQueueDelete(jobs[lane]);jobs[lane]=nullptr;}
            if(done)vQueueDelete(done);
            done=nullptr;
            mapLanes=0;
        }
        printf("[P4-DIAG][map] action=lanes lanes=%u\n",mapLanes);
    }
#endif
    if(!timer)timer=lv_timer_create(tick,100,nullptr);
}
static bool edgeSwipe(int x,int dx,int dy){
    return x<=64&&dx>=52&&abs(dy)<dx/2;
}
static void openMap(){
    pendingRelease=false;
    if(cachePressure.blocked){cachePressure.blocked=false;cachePressure.failures=0;}
    start();follow=true;change(15);
    root=box(lv_screen_active(),0,0,1024,600,0x112739,0);
    lv_obj_add_event_cb(root,[](lv_event_t*){
        root=panel=keyboard=hint=nullptr;detail=0;quotaOpen=false;
        for(auto &s:slots)s.view=nullptr;
    },LV_EVENT_DELETE,nullptr);
    base=box(root,0,0,1024,600,0x142b3c,0);
    lv_obj_add_event_cb(base,[](lv_event_t *e){
        static lv_point_t startPoint;
        static bool pending,consumed;
        auto code=lv_event_get_code(e);if(code!=LV_EVENT_PRESSING&&code!=LV_EVENT_PRESSED)return;
        auto in=lv_indev_active();if(!in)return;
        lv_point_t pt{};lv_indev_get_point(in,&pt);
        if(code==LV_EVENT_PRESSED){
            startPoint=pt;pending=pt.x<=64;consumed=false;
            showTools(false);return;
        }
        if(code!=LV_EVENT_PRESSING||consumed)return;
        lv_point_t v{};lv_indev_get_vect(in,&v);
        if(pending){
            v.x=pt.x-startPoint.x;v.y=pt.y-startPoint.y;
            if(edgeSwipe(startPoint.x,v.x,v.y)){showTools(true);consumed=true;return;}
            if(v.x>=-8&&abs(v.y)<=24)return;
            pending=false;
        }
        if((!fix.stamp&&!cfg.on[7])||(!v.x&&!v.y))return;
        follow=false;centerX=std::clamp(centerX-v.x/world(level),0.,1.);
        centerY=std::clamp(centerY-v.y/world(level),0.,1.);
        lastMapGesture=now();settleUntil=now()+180;render(networkReady);
    },LV_EVENT_ALL,nullptr);
    trail=box(root,0,0,1024,600);
    lv_obj_set_style_bg_opa(trail,0,0);lv_obj_remove_flag(trail,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(trail,drawTrail,LV_EVENT_DRAW_MAIN,nullptr);
    // Anchor the ground contact point, not the elevated cabin, to the GPS position.
    mark=box(root,464,276,96,96);
    lv_obj_set_style_bg_opa(mark,LV_OPA_TRANSP,0);
    lv_obj_remove_flag(mark,LV_OBJ_FLAG_CLICKABLE);
    truckHalo=box(mark,16,64,64,16,0x20caff,8);
    lv_obj_set_style_bg_opa(truckHalo,28,0);
    lv_obj_set_style_border_width(truckHalo,2,0);
    lv_obj_remove_flag(truckHalo,LV_OBJ_FLAG_CLICKABLE);
    for(unsigned i=0;i<8;i++){
        auto &image=truckFrames[i];
        image.header.magic=LV_IMAGE_HEADER_MAGIC;
        image.header.cf=LV_COLOR_FORMAT_ARGB8888;
        image.header.w=image.header.h=96;image.header.stride=96*4;
        image.data_size=96*96*4;image.data=truckPixels+i*96*96*4;
    }
    truckImage=lv_image_create(mark);
    lv_obj_set_pos(truckImage,0,0);
    lv_obj_remove_flag(truckImage,LV_OBJ_FLAG_CLICKABLE);
    truckSelected=-1;updateVehicle();
    hud=label(box(root,0,0,1024,44,0x081627,0),14,8,"");
    cardLed=box(root,1000,16,12,12,0x2a4058,6);
    lv_obj_set_style_bg_opa(cardLed,40,0);
    lv_obj_remove_flag(cardLed,LV_OBJ_FLAG_CLICKABLE);
    auto card=box(root,18,54,136,136,0x203d57,68);
    lv_obj_set_style_bg_grad_color(card,lv_color_hex(0x040f20),0);
    lv_obj_set_style_bg_grad_dir(card,LV_GRAD_DIR_VER,0);
    lv_obj_set_style_border_width(card,2,0);
    lv_obj_set_style_border_color(card,lv_color_hex(0x527797),0);
    lv_obj_set_style_shadow_width(card,12,0);
    lv_obj_set_style_shadow_offset_y(card,5,0);
    gauge=lv_arc_create(card);lv_obj_remove_style_all(gauge);
    lv_obj_set_size(gauge,120,120);lv_obj_center(gauge);
    lv_obj_remove_flag(gauge,LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_rotation(gauge,135);lv_arc_set_bg_angles(gauge,0,270);
    lv_arc_set_range(gauge,0,160);
    for(auto part:{LV_PART_MAIN,LV_PART_INDICATOR}){
        lv_obj_set_style_arc_width(gauge,6,part);
        lv_obj_set_style_arc_rounded(gauge,true,part);
        lv_obj_set_style_arc_color(gauge,lv_color_hex(part==LV_PART_MAIN?0x38536b:0x26ebed),part);
    }
    speed=label(card,0,0,"--");lv_obj_set_style_text_font(speed,&lv_font_montserrat_44,0);
    lv_obj_align(label(card,0,0,"km/h",0x25ceff),LV_ALIGN_BOTTOM_MID,0,-22);
    bearing=label(box(root,18,196,152,40),0,0,"--",0x45ebca);
    altitudeLabel=label(box(root,18,244,152,40),0,0,"海拔 --",0x45ebca);
    driveCard=box(root,18,474,334,42,0x0b1c2c,14);
    lv_obj_set_style_border_width(driveCard,1,0);
    lv_obj_set_style_border_color(driveCard,lv_color_hex(0x6083a2),0);
    lv_obj_set_style_bg_grad_color(driveCard,lv_color_hex(0x071323),0);
    lv_obj_set_style_bg_grad_dir(driveCard,LV_GRAD_DIR_VER,0);
    driveIcon=box(driveCard,10,5,32,32);
    lv_obj_set_style_bg_opa(driveIcon,0,0);
    lv_obj_remove_flag(driveIcon,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(driveIcon,drawDriveIcon,LV_EVENT_DRAW_MAIN,nullptr);
    driveCaption=label(driveCard,43,10,"剩余");
    driveBox=label(driveCard,90,3,"--:--");
    driveDivider=box(driveCard,196,11,1,20,0x6083a2,0);
    driveDistance=label(driveCard,208,10,"0.0 km",0xabc1d4);
    driveMessage=label(driveCard,54,72,"");
    progress=lv_bar_create(driveCard);lv_obj_remove_style_all(progress);
    lv_obj_set_pos(progress,54,88);lv_obj_set_size(progress,260,10);
    lv_obj_set_style_radius(progress,5,LV_PART_MAIN);
    lv_obj_set_style_radius(progress,5,LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(progress,255,LV_PART_MAIN);
    lv_obj_set_style_bg_color(progress,lv_color_hex(0x294965),LV_PART_MAIN);
    lv_obj_set_style_bg_opa(progress,255,LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(progress,lv_color_hex(0x26caff),LV_PART_INDICATOR);
    lv_bar_set_range(progress,0,100);
    auto addressCard=box(root,18,528,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
    lv_obj_set_style_border_width(addressCard,1,0);
    lv_obj_set_style_border_color(addressCard,lv_color_hex(0x6083a2),0);
    lv_obj_set_style_pad_hor(addressCard,12,0);
    lv_obj_set_style_pad_ver(addressCard,10,0);
    auto addressIcon=box(addressCard,0,0,24,26);
    lv_obj_set_style_bg_opa(addressIcon,LV_OPA_TRANSP,0);
    lv_obj_remove_flag(addressIcon,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(addressIcon,drawAddressIcon,LV_EVENT_DRAW_MAIN,nullptr);
    address=label(addressCard,32,0,"");
    lv_obj_set_width(address,LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(address,706,0);
    lv_label_set_long_mode(address,LV_LABEL_LONG_WRAP);
    toast=box(root,348,468,456,46,0x091827,23);
    lv_obj_remove_flag(toast,LV_OBJ_FLAG_CLICKABLE);
    toastText=label(toast,0,0,"");lv_obj_center(toastText);
    visible(toast,false);showing=-1;
    for(int i=0;i<ActivityCount;i++){nextNotice[i]=0;int phase=activity[i];if(phase!=Running)activity[i].compare_exchange_strong(phase,Idle);}
    zoom=label(box(root,934,60,76,44),0,0,"");
    lv_label_set_text_fmt(zoom,"Z%d",level);lv_obj_center(zoom);
    lv_obj_remove_flag(lv_obj_get_parent(zoom),LV_OBJ_FLAG_CLICKABLE);
    toolsLayer=box(root,0,0,1024,600,0,0);
    lv_obj_set_style_bg_opa(toolsLayer,0,0);
    lv_obj_remove_flag(toolsLayer,LV_OBJ_FLAG_CLICKABLE);
    lastMenuParked=parkedForMenu;
    showTools(parkedForMenu);
    button(toolsLayer,924,60,86,"设置",[](lv_event_t*){settings();});
    for(int i:{1,-1})button(toolsLayer,938,i==1?190:248,70,i==1?"+":"-",[](lv_event_t *e){
        showTools(true);change(level+(intptr_t)lv_event_get_user_data(e));manual=now()+30000;settleUntil=now()+180;render(networkReady);
    },i);

    button(toolsLayer,924,362,86,"定位",[](lv_event_t*){follow=true;manual=0;});
#ifndef _WIN32
    button(root,924,424,86,"关闭",[](lv_event_t*){exitRequested=true;});
#endif
    style=button(toolsLayer,796,528,106,"矢量",[](lv_event_t*){
        cfg.style=(cfg.style+1)%3;change(level);save();settleUntil=now()+180;render(networkReady);
    });
    lv_obj_add_event_cb(driveCard,[](lv_event_t*){details(3);},LV_EVENT_CLICKED,nullptr);
    side=box(root,754,44,270,556,0x0b1929,0);
    dial=box(side,70,4,130,130,0x152c40,65);
    lv_obj_add_event_cb(dial,needle,LV_EVENT_DRAW_MAIN,nullptr);
    compassText=label(side,12,122,"--",0x45ebca);
    label(side,16,161,"前方充电站");
    for(int i=0;i<2;i++){
        auto station=box(side,14,196+110*i,242,100,0x152c40);
        label(station,12,7,"距离 --     位置 --");
        label(station,12,37,"空闲 --     价格 --",0x45ebca);
        label(station,12,67,"功率 --     重卡 --",0x92bad9);
    }
    tripText=label(side,16,420,"--");
    button(side,14,470,112,"姿态",[](lv_event_t*){details(1);});
    button(side,140,470,112,"报告",[](lv_event_t*){details(2);});
    button(side,199,6,62,"X",[](lv_event_t*){visible(side,false);});
    visible(side,false);
    button(toolsLayer,924,122,86,"仪表",[](lv_event_t*){visible(side,true);lv_obj_move_to_index(side,-1);});
    menuHandle=box(root,1006,252,18,96,0x25485f,9);
    lv_obj_set_style_border_width(menuHandle,1,0);
    lv_obj_set_style_border_color(menuHandle,lv_color_hex(0x67cfe6),0);
    lv_obj_set_style_bg_color(menuHandle,lv_color_hex(0x3d6f93),LV_STATE_PRESSED);
    lv_obj_set_style_border_color(menuHandle,lv_color_hex(0xa7eafa),LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(menuHandle,16);
    auto grip=box(menuHandle,7,30,3,36,0xa7eafa,1);
    lv_obj_remove_flag(grip,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(menuHandle,[](lv_event_t*){
        showTools(lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN));
    },LV_EVENT_CLICKED,nullptr);
    tick(nullptr);
}
static void closeMap(){
    if(!root)return;
    flushTrack();dismiss();
    if(lv_obj_is_valid(root))lv_obj_delete(root);
    root=nullptr;
    for(auto &s:slots)s.view=nullptr;
    releaseMapCache();
}
}
#ifndef _WIN32
namespace esp_brookesia::apps {
class Cruise final:public systems::phone::App {
public:
    static Cruise *active;
    static void requestExit(){if(active)active->notifyCoreClosed();}
    Cruise():App("Cruise",&remote_icon,true,false,false){}
    bool init() override {active=this;cruise::closeRequest=requestExit;return true;}
    bool deinit() override {if(active==this){active=nullptr;cruise::closeRequest=nullptr;}return close();}
    bool run() override {
        cruise::closeMap();cruise::openMap();
        return true;
    }
    bool pause() override {return true;}
    bool resume() override {return true;}
    bool back() override {if(cruise::panel){cruise::dismiss();return true;}return notifyCoreClosed();}
    bool close() override {cruise::closeMap();return true;}
};
Cruise *Cruise::active = nullptr;
ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, Cruise, "Cruise", []()
{
    return std::make_shared<Cruise>();
})
}

#endif
