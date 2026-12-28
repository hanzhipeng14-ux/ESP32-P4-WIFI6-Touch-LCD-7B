#include "v2_monitor.hpp"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_heap_task_info.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include <cstdio>
#include <cstring>

namespace v2::monitor {
namespace {
// Allocator callback: no logging, allocation, task queries or external memory.
portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
struct Failures { unsigned count, bytes, caps; };
Failures failures{};
bool watching;
void IRAM_ATTR failed(size_t bytes, uint32_t caps, const char *)
{
    portENTER_CRITICAL_SAFE(&guard);
    failures = {failures.count + 1, unsigned(bytes), unsigned(caps)};
    portEXIT_CRITICAL_SAFE(&guard);
}

constexpr unsigned limit = 48, per_line = 4;
struct Snapshot {
    TaskStatus_t tasks[limit];
    task_stat_t stats[limit];
    heap_stat_t heaps[limit*4];
    heap_task_block_t blocks[2048];
};
struct Row {
    char name[configMAX_TASK_NAME_LEN];
    unsigned id, runtime, state, low, stack, ext;
    int core, used, peak, ram, dma, psram, blocks;
};
struct Batch {
    Row rows[limit];
    unsigned count, offset, flags, cost;
    int64_t time;
    Failures errors;
};
// Reuse bounded external storage, so sampling does not allocate on the heap it observes.
EXT_RAM_BSS_ATTR Snapshot scratch;
EXT_RAM_BSS_ATTR Batch batch;

void capture(int64_t now)
{
    memset(&batch, 0, sizeof(batch));
    batch.time = now;
    if (!watching) batch.flags |= 1;
    portENTER_CRITICAL(&guard);
    batch.errors = failures;
    portEXIT_CRITICAL(&guard);
    const auto n = uxTaskGetSystemState(scratch.tasks, limit, nullptr);
    if (!n || n >= limit) batch.flags |= 2;
    heap_all_tasks_stat_t info{};
    info.task_count = limit;
    info.stat_arr = scratch.stats;
    info.heap_count = limit*4;
    info.heap_stat_start = scratch.heaps;
    info.alloc_count = sizeof(scratch.blocks)/sizeof(scratch.blocks[0]);
    info.alloc_stat_start = scratch.blocks;
    if (heap_caps_get_all_task_stat(&info) != ESP_OK) {
        batch.flags |= 4;
        info.task_count = info.heap_count = info.alloc_count = 0;
    }
    if (info.task_count >= limit) batch.flags |= 4;
    for (size_t i = 0; i < info.heap_count; ++i) {
        if (scratch.heaps[i].alloc_count && !scratch.heaps[i].alloc_stat) batch.flags |= 8;
    }
    // Join by handle only. Never dereference a TCB, name pointer or stack after
    // uxTaskGetSystemState returns. Task tracking supplies copied names.
    for (unsigned i = 0; i < n + info.task_count; ++i) {
        const TaskStatus_t *task = i < n ? &scratch.tasks[i] : nullptr;
        const task_stat_t *stat = nullptr;
        if (task) {
            for (size_t j = 0; j < info.task_count; ++j)
                if (scratch.stats[j].handle == task->xHandle) { stat = &scratch.stats[j]; break; }
        } else {
            stat = &scratch.stats[i-n];
            bool found = false;
            for (unsigned j = 0; j < n; ++j) found |= scratch.tasks[j].xHandle == stat->handle;
            if (found) continue;
        }
        if (batch.count == limit) { batch.flags |= 2; break; }
        auto &r = batch.rows[batch.count++];
        r.core = r.used = r.peak = r.ram = r.dma = r.psram = r.blocks = -1;
        r.state = 5;
        if (task) {
            r.id = task->xTaskNumber;
            r.state = unsigned(task->eCurrentState);
            r.low = task->usStackHighWaterMark;
            r.runtime = uint32_t(task->ulRunTimeCounter);
            r.core = task->xCoreID == 0 || task->xCoreID == 1 ? int(task->xCoreID) : -1;
            r.ext = esp_ptr_external_ram(task->pxStackBase);
            for (size_t j = 0; j < info.alloc_count; ++j) {
                if (scratch.blocks[j].address == task->pxStackBase) {
                    r.stack = scratch.blocks[j].size;
                    break;
                }
            }
        }
        if (!stat) continue;
        for (size_t k = 0; k + 1 < sizeof(r.name) && stat->name[k]; ++k) {
            const char c = stat->name[k];
            r.name[k] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '.' ? c : '_';
        }
        r.used = int(stat->overall_current_usage);
        r.peak = int(stat->overall_peak_usage);
        if (stat->heap_count && !stat->heap_stat) { batch.flags |= 8; continue; }
        r.ram = r.dma = r.psram = r.blocks = 0;
        for (size_t j = 0; j < stat->heap_count; ++j) {
            const auto &heap = stat->heap_stat[j];
            r.blocks += int(heap.alloc_count);
            if (heap.caps & MALLOC_CAP_SPIRAM) r.psram += int(heap.current_usage);
            else if (heap.caps & MALLOC_CAP_INTERNAL) {
                r.ram += int(heap.current_usage);
                if (heap.caps & MALLOC_CAP_DMA) r.dma += int(heap.current_usage);
            }
        }
    }
    batch.cost = unsigned(esp_timer_get_time() - now);
}
}

void watch_failures()
{
    watching = heap_caps_register_failed_alloc_callback(failed) == ESP_OK;
}

void task_record(const char *device, const char *boot, char *line, size_t size)
{
    *line = 0;
    if (batch.offset >= batch.count) {
        const auto now = esp_timer_get_time();
        if (batch.time && now - batch.time < 10000000) return;
        capture(now);
    }
    int used = snprintf(line, size,
        "{\"v\":1,\"type\":\"tasks\",\"device\":\"%s\",\"boot\":\"%s\",\"us\":%lld,"
        "\"total\":%u,\"offset\":%u,\"flags\":%u,\"cost\":%u,\"workspace\":%u,"
        "\"fail\":[%u,%u,%u],\"rows\":[",
        device, boot, (long long)batch.time, batch.count, batch.offset, batch.flags, batch.cost,
        unsigned(sizeof(scratch)+sizeof(batch)), batch.errors.count, batch.errors.bytes, batch.errors.caps);
    if (used <= 0 || size_t(used)+4 >= size) { *line = 0; return; }
    for (unsigned k = 0; k < per_line && batch.offset < batch.count; ++k) {
        const auto &r = batch.rows[batch.offset];
        const int n = snprintf(line+used, size-used,
            "%s[\"%s\",%u,%d,%u,%u,%u,%u,%u,%d,%d,%d,%d,%d,%d]",
            k ? "," : "", r.name, r.id, r.core, r.state, r.runtime, r.stack, r.low, r.ext,
            r.used, r.peak, r.ram, r.dma, r.psram, r.blocks);
        if (n <= 0 || size_t(used+n)+3 > size) break;
        used += n;
        ++batch.offset;
    }
    memcpy(line+used, "]}", 3);
}
}
