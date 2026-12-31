#include "v2_storage.hpp"
#include "v2_trace.hpp"
#ifdef P4_SIM
#include <mutex>
#include <chrono>
#else
#include "card.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#endif

namespace v2::storage {
namespace {
#ifdef P4_SIM
std::mutex sim_lock;
struct Guard { std::lock_guard<std::mutex> guard{sim_lock}; };
bool inserted=true, readable=true, full, cleaned, formatted;
#else
portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
struct Guard {
    Guard() { portENTER_CRITICAL(&lock); }
    ~Guard() { portEXIT_CRITICAL(&lock); }
};
#endif
View status{};
uint32_t started_ms;
uint32_t now_ms()
{
#ifdef P4_SIM
    using namespace std::chrono;
    return uint32_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
#else
    return uint32_t(esp_timer_get_time()/1000);
#endif
}
void stage(FormatStep step)
{
    Guard guard;
    status.step=step;
    ++status.revision;
}
bool enabled, files_held, fonts_held;
Owner holder=Owner::Idle;
unsigned waiting[6]{};
unsigned priority(Owner who)
{
    switch (who) {
    case Owner::Tiles: return 0;
    case Owner::Record: case Owner::Fonts: case Owner::Config: return 1;
    case Owner::History: return 2;
    case Owner::Sync: return 3;
    case Owner::Write: return 4;
    default: return 5;
    }
}
bool ahead(unsigned p)
{
    for (unsigned i=0;i<p;++i) if (waiting[i]) return true;
    return false;
}
uint32_t epoch=1;
trace::Operation pending{};

void finish(View result, esp_err_t err)
{
    result.error=err;
#ifndef P4_SIM
    if (err!=ESP_OK) ESP_LOGW("tf","%s: %s",pending.tag.name,esp_err_to_name(err));
#endif
    trace::finish(pending,err);
    Guard guard;
    if (status.state==State::Formatting) {
        result.elapsed_s=(now_ms()-started_ms)/1000;
        result.step=status.step;
    }
    result.revision=status.revision+1;
    if (status.state==State::Mounting || status.state==State::Formatting ||
        status.state==State::Ejecting || status.state==State::Cleaning ||
        (status.state==State::Reading && result.state==State::ReadFailed)) ++epoch;
    status=result;
}

void execute()
{
    View result=view();
    esp_err_t err=ESP_OK;
    result.indexed=false;
    result.removed=0;
    for (auto &n:result.bytes) n=0;
    for (auto &n:result.files) n=0;
    if (result.state==State::Ejecting) {
#ifndef P4_SIM
        err=tf_eject();
#endif
        result={};
        result.state=err==ESP_OK ? State::Offline : State::CleanupFailed;
        finish(result,err);
        return;
    }
    if (result.state==State::Mounting) {
#ifdef P4_SIM
        if (!inserted) err=ESP_ERR_TIMEOUT;
        else { result.width=4; result.khz=40000; }
#else
        err=tf_mount(&result.width,&result.khz);
#endif
        if (err!=ESP_OK) {
            result.state=State::MountFailed;
#ifndef P4_SIM
            if (tf_cleanup_failed()) result.state=State::CleanupFailed;
#endif
            finish(result,err);
            return;
        }
    }
    esp_err_t operation=ESP_OK;
    if (result.state==State::Formatting) {
        {
            trace::Scope format({"system","storage","tf_mkfs"},pending.id);
#ifdef P4_SIM
            if (!inserted || !readable) err=ESP_FAIL;
            else { formatted=cleaned=true; full=false; }
#else
            err=tf_format();
            if (err==ESP_OK) {
                stage(FormatStep::Verify);
                uint64_t total=0,available=0;
                err=tf_capacity(&total,&available);
                if (err==ESP_OK && (!total || available>total)) err=ESP_FAIL;
            }
#endif
            format.result=err;
        }
        if (err!=ESP_OK) {
            result.state=State::ReadFailed;
#ifndef P4_SIM
            if (tf_cleanup_failed()) result.state=State::CleanupFailed;
#endif
            result.total=result.available=0;
            finish(result,err);
            return;
        }
        stage(FormatStep::Directories);
        trace::Scope dirs({"system","storage","tf_dirs"},pending.id);
#ifndef P4_SIM
        operation=tf_prepare_dirs();
#endif
        dirs.result=operation;
    } else if (result.state==State::Cleaning) {
        trace::Scope clean({"system","storage","tf_purge"},pending.id);
#ifdef P4_SIM
        if (!inserted || !readable) operation=ESP_FAIL;
        else if (!cleaned) { result.removed=2; cleaned=true; }
#else
        operation=tf_clean(&result.removed);
#endif
        clean.result=operation;
    }
    {
        if (result.last==Action::Format) stage(FormatStep::Capacity);
        trace::Scope read({"system","storage","tf_capacity"},pending.id);
#ifdef P4_SIM
        if (!inserted || !readable) err=ESP_FAIL;
        result.total=32000000000ULL;
        result.available=full ? 0 : formatted ? result.total : cleaned ? 20700000000ULL : 20600000000ULL;
#else
        err=tf_capacity(&result.total,&result.available);
#endif
        if (err==ESP_OK && (!result.total || result.available>result.total)) err=ESP_FAIL;
        read.result=err;
    }
    if (err!=ESP_OK) result.total=result.available=0;
    result.state=err==ESP_OK ? State::Ready : State::ReadFailed;
    if (err==ESP_OK) {
        if (result.last==Action::Format) stage(FormatStep::Scan);
        trace::Scope scan({"system","storage","tf_scan"},pending.id);
#ifdef P4_SIM
        if (!formatted) {
            constexpr unsigned units[]={62,18,11,9,7,4,3};
            constexpr unsigned counts[]={2450,320,128,4,512,16,28};
            for (unsigned i=0;i<7;++i) {
                result.bytes[i]=uint64_t(units[i])*100000000;
                result.files[i]=counts[i];
            }
            if (cleaned) { result.bytes[4]-=100000000; result.files[4]-=2; }
            if (full) result.bytes[6]+=result.total-(cleaned ? 11300000000ULL : 11400000000ULL);
        }
#else
        scan.result=tf_scan(result.bytes,result.files);
#endif
        result.indexed=scan.result==ESP_OK;
        if (operation==ESP_OK) operation=scan.result;
    }
    finish(result,err!=ESP_OK ? err : operation);
}

#ifndef P4_SIM
void worker(void *)
{
    execute();
    vTaskDelete(nullptr);
}
#endif

esp_err_t schedule(Action action,uint32_t parent,bool shutdown,uint32_t revision=0)
{
    const char *name=action==Action::Mount ? "tf_mount" :
                     action==Action::Refresh ? "tf_refresh" : action==Action::Eject ? "tf_eject" :
                     action==Action::Clean ? "tf_clean" : "tf_format";
    auto op=trace::begin({"system","storage",name},parent);
    View before{};
    bool accepted=false;
    {
        Guard guard;
        before=status;
        const bool can_mount=before.state==State::Offline || before.state==State::MountFailed;
        const bool destructive=action==Action::Format || action==Action::Clean;
        const bool allowed=destructive ? parent && before.state==State::Ready && before.revision==revision :
                           action==Action::Mount ? can_mount : before.attached();
        if (!fonts_held && !files_held && (enabled || shutdown) && allowed) {
            if (action==Action::Format) {
                started_ms=now_ms();
                status.step=FormatStep::FormatAndMount;
            }
            status.elapsed_s=0;
            status.last=action;
            pending=op;
            status.state=action==Action::Mount ? State::Mounting :
                         action==Action::Refresh ? State::Reading : action==Action::Format ? State::Formatting :
                         action==Action::Clean ? State::Cleaning : State::Ejecting;
            status.error=ESP_OK;
            ++status.revision;
            accepted=true;
        }
    }
    if (!accepted) {
        trace::finish(op,ESP_ERR_INVALID_STATE);
        return ESP_ERR_INVALID_STATE;
    }
#ifndef P4_SIM
    // No resident task or data buffers. Keep the ESP driver stack internal.
    if (xTaskCreatePinnedToCore(worker,"v2_tf",6144,nullptr,2,nullptr,0)!=pdPASS) {
        finish(before,ESP_ERR_NO_MEM);
        return ESP_ERR_NO_MEM;
    }
#endif
    return ESP_OK;
}
}

Activity take_activity()
{
    State state;
    { Guard guard; state=status.state; }
#ifdef P4_SIM
    return {state,false,false,false};
#else
    const unsigned bits=tf_take_activity();
    return {state,bool(bits&TF_READ),bool(bits&TF_WRITE),bool(bits&TF_ERROR)};
#endif
}
View view()
{
    Guard guard;
    View snapshot=status;
    if (snapshot.state==State::Formatting) snapshot.elapsed_s=(now_ms()-started_ms)/1000;
    return snapshot;
}
#ifndef P4_SIM
uint32_t font_epoch() { Guard guard; return epoch; }
bool claim_fonts(uint32_t expected)
{
    Guard guard;
    if (!enabled || files_held || fonts_held || ahead(1) || epoch!=expected || status.state!=State::Ready)
        return false;
    fonts_held=true;
    return true;
}
void release_fonts() { Guard guard; fonts_held=false; }
#endif
Owner owner()
{
    Guard guard;
    if (fonts_held) return Owner::Fonts;
    if (files_held) return holder;
    return status.busy()?Owner::Maintenance:Owner::Idle;
}
bool claim_files(Owner who)
{
    const auto p=priority(who);
    // Never sleep on a UI request. Workers wait outside the critical section.
    { Guard guard; ++waiting[p]; }
    for (unsigned attempt=0;;++attempt) {
        {
            Guard guard;
            if (!enabled || status.state!=State::Ready || (files_held && holder==Owner::Server)) {
                --waiting[p];
                return false;
            }
            if (!fonts_held && !files_held && !ahead(p)) {
                --waiting[p];
                files_held=true;
                holder=who;
                ++status.revision;
                return true;
            }
            if (attempt>=(who==Owner::Tiles?4u:who==Owner::Record?2u:who==Owner::Server?0u:1u)) {
                --waiting[p];
                return false;
            }
        }
#ifndef P4_SIM
        vTaskDelay(1);
#endif
    }
}
void release_files(bool fonts_changed)
{
    Guard guard;
    files_held=false;
    holder=Owner::Idle;
    if (fonts_changed) ++epoch;
    ++status.revision;
}
esp_err_t request(Action action,uint32_t parent)
{
    if (action!=Action::Mount && action!=Action::Refresh && action!=Action::Eject) return ESP_ERR_INVALID_ARG;
    return schedule(action,parent,false);
}

esp_err_t confirm(Action action,uint32_t revision,uint32_t parent)
{
    if (action!=Action::Clean && action!=Action::Format) return ESP_ERR_INVALID_ARG;
    return schedule(action,parent,false,revision);
}

esp_err_t start(Resources &)
{
    {
        Guard guard;
        if (enabled || status.busy() || status.attached() || status.state==State::CleanupFailed)
            return ESP_ERR_INVALID_STATE;
        enabled=true;
    }
    // TF is optional. A failed probe must not roll back the desktop or radio.
    request(Action::Mount);
    return ESP_OK;
}

esp_err_t stop()
{
    {
        Guard guard;
        if (files_held || fonts_held) return ESP_ERR_INVALID_STATE;
        enabled=false;
    }
#ifndef P4_SIM
    const auto deadline=esp_timer_get_time()+5000000;
#endif
    bool requested=false;
    for (;;) {
        const auto s=view();
        if (s.state==State::CleanupFailed) return s.error;
        if (!s.busy()) {
            if (!s.attached()) return ESP_OK;
            if (requested) return s.error==ESP_OK ? ESP_FAIL : s.error;
            requested=true;
            const auto err=schedule(Action::Eject,0,true);
            if (err!=ESP_OK) return err;
        }
#ifdef P4_SIM
        complete();
#else
        if (esp_timer_get_time()>=deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
#endif
    }
}

#ifdef P4_SIM
void simulate(bool present,bool can_read,bool is_full)
{
    inserted=present;
    readable=can_read;
    full=is_full;
}
void complete() { if (view().busy()) execute(); }
#endif
}
