#include "v2_storage.hpp"
#include "v2_trace.hpp"
#ifndef P4_SIM
#include "card.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#endif

namespace v2::storage {
namespace {
#ifdef P4_SIM
// Simulator completes pending operations explicitly on its UI thread.
struct Guard { ~Guard() {} };
bool inserted=true, readable=true, full;
#else
portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
struct Guard {
    Guard() { portENTER_CRITICAL(&lock); }
    ~Guard() { portEXIT_CRITICAL(&lock); }
};
#endif
View status{};
bool enabled;
trace::Operation pending{};

void finish(View result, esp_err_t err)
{
    result.error=err;
#ifndef P4_SIM
    if (err!=ESP_OK) ESP_LOGW("tf","%s: %s",pending.tag.name,esp_err_to_name(err));
#endif
    trace::finish(pending,err);
    Guard guard;
    result.revision=status.revision+1;
    status=result;
}

void execute()
{
    View result=view();
    esp_err_t err=ESP_OK;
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
        else { result.width=4; result.khz=20000; }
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
    {
        trace::Scope read({"system","storage","tf_capacity"},pending.id);
#ifdef P4_SIM
        if (!inserted || !readable) err=ESP_FAIL;
        result.total=32000000000ULL;
        result.available=full ? 0 : 20600000000ULL;
#else
        err=tf_capacity(&result.total,&result.available);
#endif
        if (err==ESP_OK && (!result.total || result.available>result.total)) err=ESP_FAIL;
        read.result=err;
    }
    if (err!=ESP_OK) result.total=result.available=0;
    result.state=err==ESP_OK ? State::Ready : State::ReadFailed;
    finish(result,err);
}

#ifndef P4_SIM
void worker(void *)
{
    execute();
    vTaskDelete(nullptr);
}
#endif

esp_err_t schedule(Action action,uint32_t parent,bool shutdown)
{
    const char *name=action==Action::Mount ? "tf_mount" :
                     action==Action::Refresh ? "tf_refresh" : "tf_eject";
    auto op=trace::begin({"system","storage",name},parent);
    View before{};
    bool accepted=false;
    {
        Guard guard;
        before=status;
        const bool can_mount=before.state==State::Offline || before.state==State::MountFailed;
        if ((enabled || shutdown) && (action==Action::Mount ? can_mount : before.attached())) {
            pending=op;
            status.state=action==Action::Mount ? State::Mounting :
                         action==Action::Refresh ? State::Reading : State::Ejecting;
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

View view() { Guard guard; return status; }
esp_err_t request(Action action,uint32_t parent) { return schedule(action,parent,false); }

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
