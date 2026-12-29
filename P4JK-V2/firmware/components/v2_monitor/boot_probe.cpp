#include "boot_probe.hpp"
#include "v2_trace.hpp"
#include "freertos/FreeRTOS.h"
#include "esp_freertos_hooks.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_private/systimer.h"
#include "soc/soc.h"
#include "soc/systimer_reg.h"
#include "soc/interrupt_core1_reg.h"
#include "soc/clic_reg.h"
#include <cstdio>
#include <cstring>
#include <cinttypes>

namespace v2::monitor::probe {
namespace {
constexpr unsigned limit = 6;
static_assert(SYSTIMER_ALARM_OS_TICK_CORE1==1 && SYSTIMER_COUNTER_OS_TICK==1);
constexpr uint32_t alarm1=SYSTIMER_TARGET1_INT_ENA;
constexpr uint32_t other_alarms=SYSTIMER_TARGET0_INT_ENA|SYSTIMER_TARGET2_INT_ENA;
constexpr bool missing_tick_irq(uint32_t ena,uint32_t raw,uint32_t status)
{
    return (ena & (other_alarms|alarm1))==other_alarms &&
           (raw & SYSTIMER_TARGET1_INT_RAW) && !(status & SYSTIMER_TARGET1_INT_ST);
}
static_assert(missing_tick_irq(5,2,0) && !missing_tick_irq(7,2,0) &&
              !missing_tick_irq(5,0,0) && !missing_tick_irq(5,2,2) &&
              !missing_tick_irq(1,2,0));
struct Point {
    uint32_t us, ticks[2], visits[2], idle[2];
    uint32_t timer[9], local[11];
};

// Called once from the main task, after both schedulers and esp_timer have
// started. Leave the pending bit intact for the normal FreeRTOS tick ISR.
bool restore_tick_irq(const Point &p)
{
    constexpr uint32_t running=SYSTIMER_TIMER_UNIT1_WORK_EN|SYSTIMER_TARGET1_WORK_EN;
    constexpr uint32_t mode=SYSTIMER_TARGET1_TIMER_UNIT_SEL|SYSTIMER_TARGET1_PERIOD_MODE;
    const uint32_t period=uint32_t(systimer_us_to_ticks(1000000UL/configTICK_RATE_HZ));
    if (!period || period>SYSTIMER_TARGET1_PERIOD || (p.timer[0]&running)!=running ||
        (p.timer[2]&(mode|SYSTIMER_TARGET1_PERIOD))!=(mode|period) ||
        // Limit this workaround to the CPU1 route observed on the failing P4.
        (p.timer[7]&63u)!=17 || !missing_tick_irq(p.timer[4],p.timer[5],p.timer[6]))
        return false;

    // Recheck the live peripheral. No hard-coded enable word or repeated feed.
    const uint32_t before=REG_READ(SYSTIMER_INT_ENA_REG);
    if (before!=p.timer[4] || !missing_tick_irq(before,REG_READ(SYSTIMER_INT_RAW_REG),
                                               REG_READ(SYSTIMER_INT_ST_REG))) return false;
    REG_SET_BIT(SYSTIMER_INT_ENA_REG,SYSTIMER_TARGET1_INT_ENA);
    const uint32_t after=REG_READ(SYSTIMER_INT_ENA_REG);
    ESP_LOGW("probe","CPU1 Tick enable %08x -> %08x",unsigned(before),unsigned(after));
    return true;
}
struct Record {
    uint64_t id;
    uint32_t mask, count;
    Point points[limit];
    uint32_t seal;
};
static_assert(sizeof(Record) <= 672);
// Best effort across a warm panic reset only. Never trust RAM after power-on.
__NOINIT_ATTR Record retained;
Record previous{};
unsigned sent, replayed;
bool initialized, watching;
bool healthy;
uint32_t last_ticks[2], last_us;
unsigned good_windows;
DRAM_ATTR uint32_t ticks[2], visits[2];
// Temporary CPU1 idle experiment. Only idle1 writes after registration.
enum : uint32_t { off, armed, active, ready, timed_out };
DRAM_ATTR uint32_t guard_state, first_cycle;
// CPU1 publishes two immutable snapshots. Never wait for an idle callback.
DRAM_ATTR uint32_t local_data[2][5], published;
inline __attribute__((always_inline)) void capture_local()
{
    const unsigned i=__atomic_load_n(&published,__ATOMIC_RELAXED);
    if (i>=2) return;
    auto &row=local_data[i];
    row[0]=esp_cpu_get_cycle_count();
    row[1]=REG_READ(INTERRUPT_CORE1_SYSTIMER_TARGET1_INT_MAP_REG);
    const unsigned line=row[1]&63u;
    row[2]=line<32 ? REG_READ(CLIC_INT_CTRL_REG(line+CLIC_EXT_INTR_NUM_OFFSET)) : 0;
    row[3]=REG_READ(CLIC_INT_THRESH_REG);
    asm volatile("csrr %0, mstatus" : "=r"(row[4]));
    __atomic_store_n(&published,i+1,__ATOMIC_RELEASE);
}
constexpr uint32_t guard_cycles = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 200000u;
static_assert(__atomic_always_lock_free(sizeof(uint32_t), nullptr));

// Each counter has one writer. No locks, allocation, time calls or logging here.
inline __attribute__((always_inline)) void bump(uint32_t *p)
{
    __atomic_store_n(p,__atomic_load_n(p,__ATOMIC_RELAXED)+1,__ATOMIC_RELAXED);
}
void IRAM_ATTR tick0() { bump(&ticks[0]); }
void IRAM_ATTR tick1() { bump(&ticks[1]); }
bool IRAM_ATTR idle0() { bump(&visits[0]); return true; }
bool IRAM_ATTR idle1()
{
    bump(&visits[1]);
    const auto state = __atomic_load_n(&guard_state,__ATOMIC_ACQUIRE);
    if (state != armed && state != active) {
        if (state==ready || state==timed_out) capture_local();
        return true;
    }
    const uint32_t now = esp_cpu_get_cycle_count();
    if (state == armed) {
        first_cycle = now;
        __atomic_store_n(&guard_state,active,__ATOMIC_RELEASE);
    }
    // Unsigned subtraction also works across a cycle-counter wrap.
    if (now - first_cycle >= guard_cycles)
        __atomic_store_n(&guard_state,timed_out,__ATOMIC_RELEASE);
    else if (__atomic_load_n(&ticks[0],__ATOMIC_RELAXED) >= 5 &&
             __atomic_load_n(&ticks[1],__ATOMIC_RELAXED) >= 5)
        __atomic_store_n(&guard_state,ready,__ATOMIC_RELEASE);
    else
        return false; // Skip only this idle wait. Interrupts stay enabled.
    capture_local();
    return true;
}
constexpr esp_freertos_tick_cb_t tick_fn[] = {tick0,tick1};
constexpr esp_freertos_idle_cb_t idle_fn[] = {idle0,idle1};

uint32_t checksum(const Record &record)
{
    uint32_t hash = 2166136261u;
    const auto *image = esp_app_get_description()->app_elf_sha256;
    for (unsigned i = 0; i < 32; ++i) hash = (hash ^ image[i])*16777619u;
    const auto *data = reinterpret_cast<const unsigned char *>(&record);
    for (size_t i = 0; i < offsetof(Record,seal); ++i) hash = (hash ^ data[i])*16777619u;
    return hash;
}

void begin()
{
    const auto reason = esp_reset_reason();
    const auto id = trace::boot_id();
    if ((reason == ESP_RST_INT_WDT || reason == ESP_RST_PANIC || reason == ESP_RST_WDT ||
         reason == ESP_RST_TASK_WDT) && retained.count && retained.count <= limit &&
        retained.id && retained.id != id && retained.mask <= 15 && retained.seal == checksum(retained))
        previous = retained;
    memset(&retained,0,sizeof(retained));
    retained.id = id;
    for (unsigned core = 0; core < 2; ++core) {
        if (esp_register_freertos_tick_hook_for_cpu(tick_fn[core],core) == ESP_OK)
            retained.mask |= 1u << core;
        if (core == 1 && retained.mask == 7)
            __atomic_store_n(&guard_state,armed,__ATOMIC_RELEASE);
        if (esp_register_freertos_idle_hook_for_cpu(idle_fn[core],core) == ESP_OK)
            retained.mask |= 4u << core;
    }
    if (retained.mask != 15) ESP_LOGW("probe","Incomplete hook mask %u",unsigned(retained.mask));
    watching = initialized = true;
}
}

void stop()
{
    if (!watching) return;
    for (unsigned core = 0; core < 2; ++core) {
        if (retained.mask & (1u << core))
            esp_deregister_freertos_tick_hook_for_cpu(tick_fn[core],core);
        if (retained.mask & (4u << core))
            esp_deregister_freertos_idle_hook_for_cpu(idle_fn[core],core);
    }
    watching = false;
}

void sample(int64_t now, const uint32_t *idle)
{
    if (!initialized) begin();
    if (!watching) return;
    if (now < 0 || now > UINT32_MAX) { stop(); return; }
    // Keep the six-point replay unchanged. Continue checking live ticks until
    // the delayed font test, without indexing past the retained record.
    if (retained.count == limit) {
        const uint32_t span=uint32_t(now)-last_us;
        const uint32_t expected=uint32_t(uint64_t(span)*configTICK_RATE_HZ/1000000);
        bool ok=retained.mask==15 && span>=900000 && span<=2000000 && expected>0;
        for (unsigned i=0;i<2;++i) {
            const auto current=__atomic_load_n(&ticks[i],__ATOMIC_RELAXED);
            const auto delta=current-last_ticks[i];
            ok=ok && delta*10ULL>=expected*9ULL && delta*10ULL<=expected*11ULL;
            last_ticks[i]=current;
        }
        last_us=uint32_t(now);
        good_windows=ok ? good_windows+1 : 0;
        healthy=now>=10000000 && good_windows>=3;
        if (healthy || now>=30000000) {
            stop();
            if (!healthy) ESP_LOGW("probe","P2 skipped: unstable dual-core ticks");
        }
        return;
    }
    Point &p = retained.points[retained.count];
    p.us = uint32_t(now);
    // Preserve the original snapshot before any startup correction.
    p.timer[0]=REG_READ(SYSTIMER_CONF_REG);
    p.timer[1]=REG_READ(SYSTIMER_UNIT1_VALUE_LO_REG);
    p.timer[2]=REG_READ(SYSTIMER_TARGET1_CONF_REG);
    p.timer[3]=REG_READ(SYSTIMER_REAL_TARGET1_LO_REG);
    p.timer[4]=REG_READ(SYSTIMER_INT_ENA_REG);
    p.timer[5]=REG_READ(SYSTIMER_INT_RAW_REG);
    p.timer[6]=REG_READ(SYSTIMER_INT_ST_REG);
    p.timer[7]=REG_READ(INTERRUPT_CORE1_SYSTIMER_TARGET1_INT_MAP_REG);
    p.timer[8]=__atomic_load_n(&guard_state,__ATOMIC_ACQUIRE);
    p.local[0]=__atomic_load_n(&published,__ATOMIC_ACQUIRE);
    for (unsigned i=0;i<p.local[0];++i)
        memcpy(p.local+1+5*i,local_data[i],sizeof(local_data[i]));
    for (unsigned i = 0; i < 2; ++i) {
        p.ticks[i] = __atomic_load_n(&ticks[i],__ATOMIC_RELAXED);
        p.visits[i] = __atomic_load_n(&visits[i],__ATOMIC_RELAXED);
        p.idle[i] = idle[i];
    }
    ++retained.count;
    __atomic_store_n(&retained.seal,checksum(retained),__ATOMIC_RELEASE);
    static bool attempted=false;
    if (retained.count==1 && retained.mask==15 && !p.ticks[1])
        attempted=restore_tick_irq(p);
    if (retained.count==2 && attempted) {
        const bool recovered=(p.timer[4]&alarm1) && p.ticks[0] && p.ticks[1];
        if (!recovered) ESP_LOGE("probe","CPU1 Tick not restored, watchdog unchanged");
        else ESP_LOGI("probe","CPU1 Tick resumed: %u",unsigned(p.ticks[1]));
    }
    if (retained.count == 2 && retained.mask == 15) {
        const auto state = __atomic_load_n(&guard_state,__ATOMIC_ACQUIRE);
        ESP_LOGI("probe","CPU1 WFI guard: %s, ticks=%u/%u",
                 state == ready ? "ready" : state == timed_out ? "timeout" :
                 state == active ? "active" : "no idle entry",
                 unsigned(p.ticks[0]),unsigned(p.ticks[1]));
    }
    if (retained.count == limit) {
        last_us=p.us;
        last_ticks[0]=p.ticks[0];
        last_ticks[1]=p.ticks[1];
    }
}

bool ticks_ready() { return healthy; }

void disconnect() { sent = replayed = 0; }

void transmit(const char *device, const char *boot, const char *image,
              char *line, size_t size, bool (*emit)(const char *))
{
    if (!initialized) return;
    // Bounded catch-up, no new UART buffer. Keep origin separate from reporting boot.
    for (unsigned budget = 0; budget < 4; ++budget) {
        const bool old = sent >= retained.count;
        const auto &r = old ? previous : retained;
        auto &index = old ? replayed : sent;
        if (index >= r.count) break;
        const auto &p = r.points[index];
        const int n = snprintf(line,size,
            "{\"v\":1,\"type\":\"boot_cpu\",\"device\":\"%s\",\"boot\":\"%s\","
            "\"image\":\"%s\",\"origin\":\"%016" PRIx64 "\",\"idx\":%u,\"mask\":%u,"
            "\"us\":%u,\"ticks\":[%u,%u],\"visits\":[%u,%u],\"idle\":[%u,%u],"
            "\"irq\":[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]}",
            device,boot,image,r.id,index,unsigned(r.mask),unsigned(p.us),
            unsigned(p.ticks[0]),unsigned(p.ticks[1]),unsigned(p.visits[0]),unsigned(p.visits[1]),
            unsigned(p.idle[0]),unsigned(p.idle[1]),
            unsigned(p.timer[0]),unsigned(p.timer[1]),unsigned(p.timer[2]),unsigned(p.timer[3]),
            unsigned(p.timer[4]),unsigned(p.timer[5]),unsigned(p.timer[6]),unsigned(p.timer[7]),
            unsigned(p.timer[8]),unsigned(p.local[0]),unsigned(p.local[1]),unsigned(p.local[2]),
            unsigned(p.local[3]),unsigned(p.local[4]),unsigned(p.local[5]),unsigned(p.local[6]),
            unsigned(p.local[7]),unsigned(p.local[8]),unsigned(p.local[9]),unsigned(p.local[10]));
        if (n <= 0 || size_t(n) >= size) { ESP_LOGE("probe","Frame overflow"); break; }
        if (!emit(line)) break;
        ++index;
    }
}
}
