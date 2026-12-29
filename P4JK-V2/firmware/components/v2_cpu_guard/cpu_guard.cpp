#include "v2_cpu_guard.hpp"
#include "freertos/FreeRTOS.h"
#include "esp_freertos_hooks.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_private/systimer.h"
#include "soc/soc.h"
#include "soc/systimer_reg.h"
#include "soc/interrupt_core1_reg.h"

namespace v2::cpu_guard {
namespace {
static_assert(SYSTIMER_ALARM_OS_TICK_CORE1==1 && SYSTIMER_COUNTER_OS_TICK==1);
static_assert(__atomic_always_lock_free(sizeof(uint32_t),nullptr));
constexpr uint32_t irq=SYSTIMER_TARGET1_INT_ENA;
constexpr uint32_t others=SYSTIMER_TARGET0_INT_ENA|SYSTIMER_TARGET2_INT_ENA;
constexpr uint32_t running=SYSTIMER_TIMER_UNIT1_WORK_EN|SYSTIMER_TARGET1_WORK_EN;
constexpr uint32_t mode=SYSTIMER_TARGET1_TIMER_UNIT_SEL|SYSTIMER_TARGET1_PERIOD_MODE;
constexpr bool missing(uint32_t ena,uint32_t raw,uint32_t status)
{
    return (ena & (others|irq))==others && (raw&SYSTIMER_TARGET1_INT_RAW)
           && !(status&SYSTIMER_TARGET1_INT_ST);
}
static_assert(missing(5,2,0) && !missing(7,2,0) && !missing(5,0,0) &&
              !missing(5,2,2) && !missing(1,2,0));

// Each counter has one ISR writer. No idle hook or change to WFI behaviour.
DRAM_ATTR uint32_t ticks[2];
void IRAM_ATTR tick0() { __atomic_store_n(&ticks[0],__atomic_load_n(&ticks[0],__ATOMIC_RELAXED)+1,__ATOMIC_RELAXED); }
void IRAM_ATTR tick1() { __atomic_store_n(&ticks[1],__atomic_load_n(&ticks[1],__ATOMIC_RELAXED)+1,__ATOMIC_RELAXED); }
constexpr esp_freertos_tick_cb_t callbacks[]={tick0,tick1};
unsigned registered;
enum class State { Initial, Checking, Done };
State state;
uint32_t verified;
int64_t started;

void restore()
{
    const uint32_t before=REG_READ(SYSTIMER_INT_ENA_REG);
    if (!missing(before,REG_READ(SYSTIMER_INT_RAW_REG),REG_READ(SYSTIMER_INT_ST_REG))) return;
    const auto period=systimer_us_to_ticks(1000000UL/configTICK_RATE_HZ);
    // Only the known P4 fault on route 17. Leave pending status to the OS ISR.
    if (!period || period>SYSTIMER_TARGET1_PERIOD ||
        (REG_READ(SYSTIMER_CONF_REG)&running)!=running ||
        (REG_READ(SYSTIMER_TARGET1_CONF_REG)&(mode|SYSTIMER_TARGET1_PERIOD))!=(mode|period) ||
        (REG_READ(INTERRUPT_CORE1_SYSTIMER_TARGET1_INT_MAP_REG)&63u)!=17 ||
        __atomic_load_n(&ticks[1],__ATOMIC_RELAXED)!=0 ||
        REG_READ(SYSTIMER_INT_ENA_REG)!=before ||
        !missing(before,REG_READ(SYSTIMER_INT_RAW_REG),REG_READ(SYSTIMER_INT_ST_REG))) return;
    REG_SET_BIT(SYSTIMER_INT_ENA_REG,SYSTIMER_TARGET1_INT_ENA);
    ESP_LOGW("cpu_guard","CPU1 tick enable %x -> %x",unsigned(before),
             unsigned(REG_READ(SYSTIMER_INT_ENA_REG)));
}
}

bool ready() { return __atomic_load_n(&verified,__ATOMIC_ACQUIRE)!=0; }

void stop()
{
    while (registered) {
        --registered;
        esp_deregister_freertos_tick_hook_for_cpu(callbacks[registered],registered);
    }
    state=State::Done;
}

void check(int64_t now_us)
{
    if (state==State::Done) return;
    if (state==State::Initial) {
        for (;registered<2;++registered) {
            if (esp_register_freertos_tick_hook_for_cpu(callbacks[registered],registered)!=ESP_OK) {
                ESP_LOGE("cpu_guard","Cannot verify tick on CPU%u",registered);
                stop();
                return;
            }
        }
        started=now_us;
        state=State::Checking;
        restore();
        return;
    }
    // Manual refreshes can arrive immediately. Do not block boot to wait for ticks.
    if (now_us-started<100000) return;
    const auto a=__atomic_load_n(&ticks[0],__ATOMIC_RELAXED);
    const auto b=__atomic_load_n(&ticks[1],__ATOMIC_RELAXED);
    if (!a || !b || !(REG_READ(SYSTIMER_INT_ENA_REG)&irq))
        ESP_LOGE("cpu_guard","Tick verification failed %u/%u",unsigned(a),unsigned(b));
    else {
        __atomic_store_n(&verified,1u,__ATOMIC_RELEASE);
        ESP_LOGI("cpu_guard","Tick verified %u/%u",unsigned(a),unsigned(b));
    }
    stop();
}
}
