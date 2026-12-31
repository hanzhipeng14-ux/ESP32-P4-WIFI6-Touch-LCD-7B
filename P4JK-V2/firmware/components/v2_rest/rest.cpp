#include "rules.hpp"
#include "v2_storage.hpp"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "esp_vbat.h"
#include "esp_private/esp_clk.h"
#include "esp_attr.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <atomic>
#include <ctime>
#include <cstdio>
#include <sys/stat.h>
#include <cstddef>
#if CONFIG_ESP_VBAT_USE_RECHARGEABLE_BATTERY
#error "CR1220 must not be charged"
#endif

namespace v2::rest {
namespace {
EXT_RAM_BSS_ATTR static Rules state;
EXT_RAM_BSS_ATTR static Saved pending;
portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
struct Guard {
    Guard(){ portENTER_CRITICAL(&mux); }
    ~Guard(){ portEXIT_CRITICAL(&mux); }
};
struct Request {Action action; int delta; unsigned reason,serial;};
Request request{};
bool posted{},enabled{},saving{},failed{},card_pending{},rtc_bad{};
int result{};
Status current{};
uint32_t last_save{},retry{},boot_stamp{};
int64_t previous{},wait_start{};
std::atomic<int> io{};
constexpr char root[]=CONFIG_BSP_SD_MOUNT_POINT "/rest";
uint32_t utc_now()
{
    auto t=time(nullptr);
    return t>=1704067200LL && t<4102444800LL?uint32_t(t):0;
}
uint32_t crc(const Saved &s)
{
    return esp_rom_crc32_le(0,reinterpret_cast<const uint8_t *>(&s),offsetof(Saved,crc));
}
void restore()
{
    nvs_handle_t h{};
    const auto err=nvs_open("rest2",NVS_READONLY,&h);
    if (err==ESP_ERR_NVS_NOT_FOUND) return;
    if (err!=ESP_OK) { failed=true; return; }
    for (const char *k:{"a","b"}) {
        size_t n=sizeof pending;
        const auto r=nvs_get_blob(h,k,&pending,&n);
        if (r==ESP_ERR_NVS_NOT_FOUND) continue;
        if (r || n!=sizeof pending || pending.signature!=state.db.signature ||
            crc(pending)!=pending.crc || pending.mode>Done || pending.drive>604800 ||
            pending.rest>extra_rest || pending.archived>pending.changes) { failed=true; continue; }
        if (pending.changes-pending.archived>10) { failed=true; continue; }
        if (pending.seq>state.db.seq) state.db=pending;
    }
    nvs_close(h);
    auto &s=state.db;
    card_pending=s.changes>s.archived;
    if (s.mode!=Drive && s.mode!=Park) return;
    const uint32_t now=utc_now();
    const auto counter=uint32_t(esp_clk_rtc_time()/1000000);
    const bool rtc=!rtc_bad && s.rtc && counter>=s.rtc;
    const unsigned gap=now && s.utc && now>=s.utc?now-s.utc:rtc?counter-s.rtc:UINT32_MAX;
    if (gap<=60) s.drive=std::min<uint32_t>(604800u,s.drive+gap);
    else {
        s.uncertain=true;
        boot_stamp=s.utc;
        wait_start=esp_timer_get_time()/1000;
    }
    // Power-off does not prove uninterrupted parking, even at the same location.
    if (s.mode==Park) { s.rest=0; s.mode=Drive; s.uncertain=true; }
    state.dirty=true;
}
bool append(const Entry &e,unsigned id)
{
    tm local{};
    time_t t=e.utc;
    if (t) localtime_r(&t,&local);
    char path[96];
    mkdir(root,0755);
    mkdir(CONFIG_BSP_SD_MOUNT_POINT "/rest/calibration",0755);
    snprintf(path,sizeof path,"%s/calibration/%04u-%02u.csv",root,
             t?unsigned(local.tm_year+1900):0u,t?unsigned(local.tm_mon+1):0u);
    auto *f=fopen(path,"a");
    if (!f) return false;
    int n=fprintf(f,"%u,%u,%u,%u,%d,%u,%u,%u,%u,%u,%u\n",id,unsigned(e.utc),
        unsigned(e.kind),unsigned(e.reason),int(e.delta),unsigned(e.drive),unsigned(e.rest),
        unsigned(e.metres),unsigned(e.gap),unsigned(e.short_stop),unsigned(e.creep));
    return fclose(f)==0 && n>0;
}
void write_job(void *)
{
    nvs_handle_t h{};
    pending.crc=crc(pending);
    auto err=nvs_open("rest2",NVS_READWRITE,&h);
    if (!err) {
        err=nvs_set_blob(h,pending.seq%2?"a":"b",&pending,sizeof pending);
        if (!err) err=nvs_commit(h);
        nvs_close(h);
    }
    if (!err && pending.archived<pending.changes && storage::view().attached() &&
        storage::claim_files(storage::Owner::Config)) {
        while (pending.archived<pending.changes &&
            append(pending.entries[pending.archived%10],pending.archived+1)) ++pending.archived;
        storage::release_files(false);
    }
    io.store(err?-1:2);
    vTaskDelete(nullptr);
}
void collect()
{
    if (!saving || io.load()==1) return;
    saving=false;
    failed=io.load()<0;
    if (failed) { state.dirty=true; retry=last_save+15; return; }
    state.db.seq=pending.seq;
    if (state.db.archived<pending.archived) {
        state.db.archived=pending.archived;
        state.dirty=true;
    }
    card_pending=state.db.changes>state.db.archived;
    if (result==1 && pending.changes==state.db.changes) result=2;
}
void save(uint32_t now,bool force=false)
{
    if (saving || (!force && now<retry)) return;
    auto &s=state.db;
    const unsigned period=s.drive>=13800?15:s.drive>=12600?30:60;
    if (!force && !state.dirty && (now-last_save<period ||
        ((s.mode==Idle || s.mode==Done) && !(card_pending && storage::view().attached())))) return;
    pending=s; ++pending.seq;
    pending.utc=utc_now();
    pending.rtc=rtc_bad?0:uint32_t(esp_clk_rtc_time()/1000000);
    last_save=now;
    io.store(1);
    if (xTaskCreatePinnedToCore(write_job,"rest_save",5120,nullptr,1,nullptr,1)!=pdPASS) {
        failed=state.dirty=true; retry=now+15; io=-1; return;
    }
    state.dirty=false; saving=true;
}
}
esp_err_t start(Resources &)
{
    rtc_bad=esp_vbat_get_battery_state()==ESP_VBAT_STATE_LOWBATTERY;
    state.db.signature=0x52535432;
    state.db.learning=state.db.automatic=true;
    restore();
    sensors::rest_gps(true);
    enabled=true;
    return ESP_OK;
}
void tick()
{
    if (!enabled) return;
    collect();
    const int64_t now=esp_timer_get_time()/1000;
    const unsigned sec=unsigned(now/1000);
    if (!previous) previous=now;
    unsigned dt=unsigned((now-previous)/1000);
    previous+=int64_t(dt)*1000;
    const auto f=sensors::road_fix();
    if (!f.ms && sec%10==0) sensors::rest_gps(true);
    auto &s=state.db;
    const auto utc=utc_now();
    if (boot_stamp && utc) {
        const int64_t gap=int64_t(utc)-boot_stamp-(now-wait_start)/1000;
        if (gap>=0 && gap<=60 && (s.mode==Drive || s.mode==Park)) s.drive=std::min<uint32_t>(604800u,s.drive+unsigned(gap));
        boot_stamp=0;
    }
    state.advance(dt,now,f);
    Request cmd{};
    bool act=false;
    {
        Guard lock;
        if (posted && !saving) { act=true; cmd=request; posted=false; }
    }
    if (act) {
        Guard write;
        const bool full=s.changes-s.archived>=10 && cmd.action<=Restart;
        if (full) result=-2;
        else if (state.adjust(cmd.action,cmd.delta,cmd.reason,cmd.serial,utc)) {
            result=1; boot_stamp=0;
            if (cmd.action<=Restart) s.uncertain=false;
        } else result=-1;
    }
    static bool charging=false;
    const auto power=sensors::gauge();
    if (power.percent>=0) {
        if (charging && power.milliamps>30 && (s.mode==Drive || s.mode==Park)) state.dirty=true;
        if (std::abs(power.milliamps)>30) charging=power.milliamps<0;
    }
    save(sec);
    const unsigned margin=s.automatic?s.margin:0;
    Guard lock;
    current={s.drive,s.rest,uint32_t(s.metres),margin,s.serial,s.mode,state.locked,
        state.stopped && !state.suspect,s.uncertain,s.drive>=limit,
        s.mode==Park || s.mode==Extra || s.mode==Done || s.drive+margin>=10800 || now<state.popup,
        failed,posted || result==1,card_pending,s.learning,s.automatic,utc!=0,result};
}
esp_err_t stop()
{
    enabled=false;
    sensors::rest_gps(false);
    while (saving) { collect(); if (saving) vTaskDelay(1); }
    save(unsigned(esp_timer_get_time()/1000000),true);
    while (saving) { collect(); if (saving) vTaskDelay(1); }
    return failed?ESP_FAIL:ESP_OK;
}
Status status() { Guard lock; return current; }
bool command(Action a,int delta,unsigned why,uint32_t serial)
{
    Guard lock;
    if (posted || current.pending || !current.stopped || !current.locked || current.serial!=serial) return false;
    request={a,delta,why,serial}; posted=true; current.pending=true; current.result=1;
    return true;
}
Entry history(unsigned i)
{
    Guard lock;
    const auto n=state.db.changes;
    return i<10 && i<n?state.db.entries[(n-1-i)%10]:Entry{};
}
Insight insight(unsigned reason)
{
    Guard lock;
    if (reason>=6) return {};
    auto v=state.db.stats[reason];
    return {v.count?v.sum/int(v.count):0,v.count};
}
}
