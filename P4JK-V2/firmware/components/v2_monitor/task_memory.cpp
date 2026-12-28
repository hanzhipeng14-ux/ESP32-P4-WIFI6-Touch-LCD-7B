#include "v2_monitor.hpp"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_heap_task_info.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include <cstdio>
#include <cstring>
#include <new>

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
    TaskHandle_t handle;
    unsigned id, runtime, state, low, stack, ext;
    int core, used, peak, ram, dma, psram, blocks;
};
struct Batch {
    Row rows[limit];
    unsigned count, offset, flags, cost, block_count, block_pos, live_count;
    int64_t time;
    Failures errors;
};
// Reuse bounded external storage, so sampling does not allocate on the heap it observes.
struct Workspace {
    Snapshot scratch;
    Batch batch;
    int64_t last_blocks;
};
Workspace *workspace;

void capture(int64_t now)
{
    auto &batch = workspace->batch;
    auto &scratch = workspace->scratch;
    memset(&batch, 0, sizeof(batch));
    batch.time = now;
    auto &last_blocks = workspace->last_blocks;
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
    batch.live_count = unsigned(n);
    if (!last_blocks || now - last_blocks >= 60000000) {
        batch.block_count = unsigned(info.alloc_count);
        last_blocks = now;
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
        r.handle = task ? task->xHandle : stat->handle;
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
    // Tasks without tracked allocations have no heap name. Match live handles
    // using the kernel lookup, never a potentially expired pcTaskName pointer.
    static const char *const known[] = {"IDLE0", "IDLE1", "lvgl", "esp_timer", "Tmr Svc",
        "sdio_write", "sdio_read", "sdio_process_rx", "sdio_rx_buf", "rpc_rx", "rpc_tx",
        "main", "ipc0", "ipc1", "v2_wifi", "tcpip", "sys_evt"};
    for (const char *name : known) {
        if (strlen(name) >= configMAX_TASK_NAME_LEN) continue;
        const auto handle = xTaskGetHandle(name);
        if (!handle) continue;
        for (unsigned i = 0; i < n; ++i) {
            auto &r = batch.rows[i];
            if (r.handle != handle || r.name[0]) continue;
            for (unsigned k = 0; name[k]; ++k) r.name[k] = name[k] == ' ' ? '_' : name[k];
        }
    }
    batch.cost = unsigned(esp_timer_get_time() - now);
}
}

bool details(bool on)
{
    if (on && !workspace) {
        void *mem = heap_caps_malloc(sizeof(Workspace), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!mem) return false;
        workspace = new (mem) Workspace{};
    } else if (!on && workspace) {
        workspace->~Workspace();
        heap_caps_free(workspace);
        workspace = nullptr;
    }
    return true;
}

// Keep only snapshot-local row indices, region and size on the wire. Never
// transmit addresses or payloads. Reuse scratch until the last part is sent.
void block_record(const char *device, const char *boot, char *line, size_t size)
{
    *line = 0;
    if (!workspace) return;
    auto &batch = workspace->batch;
    auto &scratch = workspace->scratch;
    if (batch.block_pos >= batch.block_count) return;
    const int header = snprintf(line, size,
        "{\"v\":1,\"type\":\"blocks\",\"device\":\"%s\",\"boot\":\"%s\",\"us\":%lld,"
        "\"total\":%u,\"offset\":%u,\"data\":\"",
        device, boot, (long long)batch.time, batch.block_count, batch.block_pos);
    if (header < 0 || size_t(header) + 15 > size) { *line = 0; return; }
    size_t used = size_t(header);
    for (unsigned i = 0; i < 60 && batch.block_pos < batch.block_count && used + 15 <= size; ++i) {
        const auto &b = scratch.blocks[batch.block_pos++];
        unsigned owner = 63, stack = 63;
        for (unsigned j = 0; j < batch.count; ++j) {
            if (batch.rows[j].handle == b.task) owner = j;
            if (j < batch.live_count && scratch.tasks[j].pxStackBase == b.address) stack = j;
        }
        if (esp_ptr_external_ram(b.address)) owner |= 0x80;
        else if (!esp_ptr_internal(b.address)) owner |= 0x40;
        snprintf(line + used, size - used, "%02x%02x%08x", owner, stack, unsigned(b.size));
        used += 12;
    }
    memcpy(line + used, "\"}", 3);
}

void watch_failures()
{
    watching = heap_caps_register_failed_alloc_callback(failed) == ESP_OK;
}

void task_record(const char *device, const char *boot, char *line, size_t size)
{
    *line = 0;
    if (!workspace) return;
    auto &batch = workspace->batch;
    if (batch.offset >= batch.count) {
        if (batch.block_pos < batch.block_count) return;
        const auto now = esp_timer_get_time();
        if (batch.time && now - batch.time < 10000000) return;
        capture(now);
    }
    int used = snprintf(line, size,
        "{\"v\":1,\"type\":\"tasks\",\"device\":\"%s\",\"boot\":\"%s\",\"us\":%lld,"
        "\"total\":%u,\"offset\":%u,\"flags\":%u,\"cost\":%u,\"workspace\":%u,"
        "\"fail\":[%u,%u,%u],\"rows\":[",
        device, boot, (long long)batch.time, batch.count, batch.offset, batch.flags, batch.cost,
        unsigned(sizeof(Workspace)), batch.errors.count, batch.errors.bytes, batch.errors.caps);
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
