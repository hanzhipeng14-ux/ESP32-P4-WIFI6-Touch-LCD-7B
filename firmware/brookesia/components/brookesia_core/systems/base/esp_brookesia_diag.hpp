/*
 * SPDX-FileCopyrightText: 2024-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/*
 * 统一监控接口（预留给全功能诊断程序）。
 *
 * 约定：
 *  - 所有输出统一以 "[P4-DIAG]" 开头，供电脑端监控器解析。
 *  - 应用生命周期由基类自动打点（install/uninstall/run/resume/pause/close）。
 *  - 新功能可在关键阶段用 Stage/StageScope 记录耗时，格式固定为
 *    "[P4-DIAG][stage] tag=<名称> us=<微秒>"。
 *  - 新增、删除或修改应用后，只需保持上述格式即可被监控器感知。
 *  - 强制约定：新增或修改功能时必须接入监控（用 StageScope/Stage 记录关键阶段耗时，
 *    并关注内存与任务栈变化），不得删除或绕过基类的生命周期打点；详见仓库 AGENTS.md。
 *  - 本头文件只依赖 esp_timer，不引入 LVGL 或其他子系统。
 */

#include <atomic>
#include <cstdint>
#include <cstdio>
#include "esp_timer.h"

namespace esp_brookesia::diag {

static inline int64_t nowUs()
{
    return esp_timer_get_time();
}

static inline uint64_t nowMs()
{
    return static_cast<uint64_t>(esp_timer_get_time() / 1000);
}

/* 一次性的生命周期记录：app=应用名、action=动作、id=应用编号。 */
static inline void appLifecycle(const char *app, const char *action, int id, int64_t micros)
{
    std::printf("[P4-DIAG][app] name=%s action=%s id=%d us=%lld\r\n",
                app ? app : "?", action ? action : "?", id, static_cast<long long>(micros));
}

/*
 * 作用域计时器：构造时记下起点，析构时按行动作打印一次。
 * 用法：
 *   {
 *       StageScope diag("cruise.io.fetch", appName, id);
 *       ...
 *   }
 * 自动在作用域结束时输出，适合在 return 前不需要手工打点的场景。
 */
class StageScope {
public:
    StageScope(const char *tag, const char *app = nullptr, int id = -1)
        : _tag(tag), _app(app), _id(id), _start(nowUs()) {}
    ~StageScope()
    {
        const int64_t cost = nowUs() - _start;
        std::printf("[P4-DIAG][stage] tag=%s app=%s id=%d us=%lld\r\n",
                    _tag ? _tag : "?", _app ? _app : "-", _id, static_cast<long long>(cost));
    }
    StageScope(const StageScope &) = delete;
    StageScope &operator=(const StageScope &) = delete;

private:
    const char *_tag;
    const char *_app;
    int _id;
    int64_t _start;
};

/* 手工记录一段已知耗时。 */
static inline void stage(const char *tag, int64_t micros)
{
    std::printf("[P4-DIAG][stage] tag=%s us=%lld\r\n", tag ? tag : "?", static_cast<long long>(micros));
}

/*
 * 高频阶段聚合器：只累计次数、总耗时和最大耗时，不逐次打印。
 * 适合 tick/render 等每秒调用多次的阶段；由调用方低频调用 report() 汇总输出一行：
 *   [P4-DIAG][stage] tag=<名称> app=<应用> id=<编号> n=<次数> us=<平均微秒> max=<最大微秒>
 * add() 可跨线程调用；report() 读取后清零，本周期内没有调用的阶段不输出。
 * 电脑端监控器会把 n 次合并计入该阶段（us 为平均耗时，max 为最大耗时）。
 */
class StageAgg {
public:
    explicit StageAgg(const char *tag, const char *app = nullptr, int id = -1)
        : _tag(tag), _app(app), _id(id) {}

    void add(int64_t micros)
    {
        if (micros < 0) {
            micros = 0;
        }
        if (micros > 0x7fffffff) {
            micros = 0x7fffffff;
        }
        const uint32_t value = static_cast<uint32_t>(micros);
        _count.fetch_add(1, std::memory_order_relaxed);
        _sum.fetch_add(static_cast<uint64_t>(value), std::memory_order_relaxed);
        uint32_t prev = _max.load(std::memory_order_relaxed);
        while (value > prev &&
               !_max.compare_exchange_weak(prev, value, std::memory_order_relaxed)) {
        }
    }

    void report()
    {
        const uint32_t count = _count.exchange(0, std::memory_order_relaxed);
        const uint64_t sum = _sum.exchange(0, std::memory_order_relaxed);
        const uint32_t peak = _max.exchange(0, std::memory_order_relaxed);
        if (count == 0 && peak == 0) {
            return;
        }
        std::printf("[P4-DIAG][stage] tag=%s app=%s id=%d n=%u us=%llu max=%u\r\n",
                    _tag ? _tag : "?", _app ? _app : "-", _id,
                    static_cast<unsigned>(count),
                    static_cast<unsigned long long>(count ? sum / count : 0),
                    static_cast<unsigned>(peak));
    }

private:
    const char *_tag;
    const char *_app;
    int _id;
    std::atomic<uint32_t> _count{0};
    std::atomic<uint64_t> _sum{0};
    std::atomic<uint32_t> _max{0};
};

/* 作用域形式：离开作用域时把耗时计入聚合器。 */
class StageAggScope {
public:
    explicit StageAggScope(StageAgg &agg) : _agg(agg), _start(nowUs()) {}
    ~StageAggScope()
    {
        _agg.add(nowUs() - _start);
    }
    StageAggScope(const StageAggScope &) = delete;
    StageAggScope &operator=(const StageAggScope &) = delete;

private:
    StageAgg &_agg;
    int64_t _start;
};

} // namespace esp_brookesia::diag
