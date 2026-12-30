#include "v2_events.hpp"
#include "road.hpp"
#include "esp_attr.h"
extern "C" { DRAM_ATTR volatile unsigned v2_dsi_short=0; }
namespace v2::road {
RTC_NOINIT_ATTR static Row last;
void save(const Row &r) { last=r; }
void clear() { last.checksum=0; }
Row previous()
{
    Row r=last;
    clear();
    if (r.version!=1 || r.checksum!=sum(r)) return {};
    return r;
}
}

namespace v2 {
esp_err_t Events::bind()
{
    // A private group avoids consuming task notifications used by drivers.
    if (signals_) return ESP_ERR_INVALID_STATE;
    signals_ = xEventGroupCreateStatic(&storage_);
    return signals_ ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t Events::request(uint32_t flags)
{
    if (!signals_) return ESP_ERR_INVALID_STATE;
    if (!flags || (flags & ~(SampleNow | Stop))) return ESP_ERR_INVALID_ARG;
    xEventGroupSetBits(signals_, flags);
    return ESP_OK;
}

uint32_t Events::wait(TickType_t timeout)
{
    return xEventGroupWaitBits(signals_, SampleNow | Stop, pdTRUE, pdFALSE, timeout);
}

void Events::publish(const Sample &value)
{
    portENTER_CRITICAL(&lock_);
    latest_ = value;
    portEXIT_CRITICAL(&lock_);
}

Sample Events::read()
{
    portENTER_CRITICAL(&lock_);
    const Sample result = latest_;
    portEXIT_CRITICAL(&lock_);
    return result;
}
}
