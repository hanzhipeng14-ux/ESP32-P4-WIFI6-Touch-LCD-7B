#include "input.h"
/*
 * SPDX-FileCopyrightText: 2023-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <algorithm>
#include <atomic>
#include <string>
#include <iterator>
#include <new>
#include <vector>
#include "esp_lv_adapter_display.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_brookesia.hpp"
#include "boost/thread.hpp"
#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Main"
#include "esp_lib_utils.h"

#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include <cstdio>
#include <cstring>

#include "board.h"
#include "board_wifi.h"
#include "systems/base/esp_brookesia_diag.hpp"
#include "SettingsStorage.hpp"
#include "BootLoading.hpp"

using namespace esp_brookesia;
using namespace esp_brookesia::gui;
using namespace esp_brookesia::systems::phone;

constexpr bool EXAMPLE_SHOW_MEM_INFO = true;
constexpr bool EXAMPLE_SHOW_MEM_INFO_LOG = true;
// 后期需要音频时改回 true 即可恢复开机音频初始化；当前为节省内部 RAM 跳过。
constexpr bool ENABLE_BOOT_AUDIO = false;
// 当前不需要相机，安装应用时跳过 Camera；后期恢复改回 true。
constexpr bool ENABLE_CAMERA_APP = false;

/*
 * Apps register themselves with ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR and
 * are installed from the registry. This table only sets the home-screen order
 * and the boot stage shown while each group installs; names are the app names.
 * Registered apps that are not listed here are installed after the last group.
 */
struct BootAppGroup {
    const char *status;
    int progress;
    std::vector<const char *> apps;
};

static const BootAppGroup BOOT_APP_GROUPS[] = {
    {"Loading application registry...", 65, {"DrawPanel", "Squareline"}},
    {"Loading tools...",                74, {"Calculator", "SpecAnalyzer", "Remote"}},
    {"Loading media...",                82, {"MusicPlayer", "VideoPlayer"}},
    {"Loading system applications...",  90, {"RS485", "CAN", "Settings", "AIChats"}},
};

static std::atomic<bool> s_wifi_connected{false};

// Runs in the Wi-Fi service publisher task; only record the state for the status bar timer.
static void wifi_service_status_handler(const adf_event_t *event, void *ctx)
{
    (void)ctx;

    switch (event->event_id) {
    case BOARD_WIFI_EVENT_STA_GOT_IP:
        s_wifi_connected.store(true, std::memory_order_relaxed);
        break;
    case BOARD_WIFI_EVENT_STA_LOST_IP:
    case BOARD_WIFI_EVENT_DISCONNECTED:
        s_wifi_connected.store(false, std::memory_order_relaxed);
        break;
    default:
        break;
    }
}

static void subscribe_wifi_status_events()
{
    esp_err_t ret = board_wifi_service_subscribe(BOARD_WIFI_EVENT_ANY, wifi_service_status_handler, nullptr);
    if (ret != ESP_OK) {
        ESP_LOGW(ESP_UTILS_LOG_TAG, "Subscribe Wi-Fi service events failed: %s", esp_err_to_name(ret));
    }
}

static bool is_wifi_connected()
{
    return s_wifi_connected.load(std::memory_order_relaxed);
}

static void log_heap_caps_snapshot(const char *stage, const char *name, uint32_t caps)
{
    const size_t total = heap_caps_get_total_size(caps);
    if (total == 0) {
        ESP_UTILS_LOGI("[MEM][%s] %s unavailable (total=0)", stage, name);
        return;
    }

    ESP_UTILS_LOGI(
        "[MEM][%s] %s bytes free=%zu min=%zu largest=%zu total=%zu",
        stage,
        name,
        heap_caps_get_free_size(caps),
        heap_caps_get_minimum_free_size(caps),
        heap_caps_get_largest_free_block(caps),
        total
    );
}

static void log_memory_snapshot(const char *stage)
{
    log_heap_caps_snapshot(stage, "INTERNAL", MALLOC_CAP_INTERNAL);
    log_heap_caps_snapshot(stage, "DMA", MALLOC_CAP_DMA);
    log_heap_caps_snapshot(stage, "PSRAM", MALLOC_CAP_SPIRAM);
}

/* 把任务名转成日志里可安全解析的标识：非字母数字替换为下划线。 */
static void diag_copy_task_name(char *dst, size_t size, const char *src)
{
    if (size == 0) {
        return;
    }
    if (src == nullptr || src[0] == '\0') {
        src = "unnamed";
    }
    size_t i = 0;
    for (; i + 1 < size && src[i] != '\0'; ++i) {
        const char c = src[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        dst[i] = ok ? c : '_';
    }
    dst[i] = '\0';
}

/* 内存分配失败回调：只记录一行并打印，带重入保护，避免 printf 失败时递归。 */
static void log_alloc_failure(size_t size, uint32_t caps, const char *function_name)
{
    static std::atomic<bool> in_hook{false};
    if (in_hook.exchange(true)) {
        return;
    }

    const bool spiram = (caps & MALLOC_CAP_SPIRAM) != 0;
    const uint32_t pool_caps = spiram ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL;
    const char *pool = (caps & MALLOC_CAP_SPIRAM) ? "SPIRAM"
                       : ((caps & MALLOC_CAP_DMA) ? "DMA" : ((caps & MALLOC_CAP_INTERNAL) ? "INTERNAL" : "OTHER"));
    char caps_text[40];
    std::snprintf(caps_text, sizeof(caps_text), "%.8s(0x%x)", pool, static_cast<unsigned>(caps));
    char task_name[32];
    diag_copy_task_name(task_name, sizeof(task_name), pcTaskGetName(nullptr));

    std::printf(
        "[P4-DIAG][mem] size=%u caps=%s free=%u largest=%u task=%s fn=%s\r\n",
        static_cast<unsigned>(size),
        caps_text,
        static_cast<unsigned>(heap_caps_get_free_size(pool_caps)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(pool_caps)),
        task_name,
        function_name ? function_name : "?");
    in_hook.store(false);
}

/*
 * 系统级 CPU 与任务栈汇总（[P4-DIAG][cpu] + [P4-MEM][stack]），供电脑端监控器解析。
 * 依赖 FreeRTOS 运行时间统计（sdkconfig.defaults 已开启）；用前后两次采样差值计算
 * 周期内的空闲率和占用最高任务，避免计数器回绕影响。每 5 秒调用一次。
 */
struct TaskRunSample {
    uint32_t number;
    uint32_t run;
};
#if (configGENERATE_RUN_TIME_STATS == 1)
static TaskRunSample s_prev_task_run[64];
static size_t s_prev_task_run_count = 0;
static uint32_t s_prev_total_run = 0;
static bool s_prev_total_valid = false;
static unsigned s_stack_print_countdown = 0;
#endif

static void log_cpu_diag(const char *stage)
{
#if (configGENERATE_RUN_TIME_STATS == 1)
    const UBaseType_t task_count = uxTaskGetNumberOfTasks();
    const UBaseType_t capacity = task_count + 4;
    TaskStatus_t *status = static_cast<TaskStatus_t *>(
        heap_caps_malloc(sizeof(TaskStatus_t) * capacity, MALLOC_CAP_INTERNAL));
    if (status == nullptr) {
        std::printf("[P4-DIAG][cpu] stage=%s task_count=%u sample_failed=1\r\n",
                    stage, static_cast<unsigned>(task_count));
        return;
    }

    configRUN_TIME_COUNTER_TYPE total = 0;
    const UBaseType_t filled = uxTaskGetSystemState(status, capacity, &total);
    const uint32_t total_now = static_cast<uint32_t>(total);
    const uint32_t dt = s_prev_total_valid ? (total_now - s_prev_total_run) : 0;

    /* 任务栈明细每 6 次采样（约 30 秒）输出一轮，避免每 5 秒刷出几十行串口日志。 */
    const bool print_stacks = (s_stack_print_countdown == 0);
    s_stack_print_countdown = print_stacks ? 5 : (s_stack_print_countdown - 1);

    uint64_t idle_delta = 0;
    uint32_t top_delta[3] = {0, 0, 0};
    char top_name[3][24] = {{0}, {0}, {0}};
    const char *min_stack_name = nullptr;
    unsigned min_stack_free = 0;

    for (UBaseType_t i = 0; i < filled; ++i) {
        const TaskStatus_t &task = status[i];
        const char *name = task.pcTaskName[0] ? task.pcTaskName : "unnamed";
        const unsigned stack_free = static_cast<unsigned>(task.usStackHighWaterMark);

        if (print_stacks) {
            char safe_name[32];
            diag_copy_task_name(safe_name, sizeof(safe_name), name);
            std::printf("[P4-MEM][stack] %s_free=%u bytes\r\n", safe_name, stack_free);
        }
        if (min_stack_name == nullptr || stack_free < min_stack_free) {
            min_stack_name = name;
            min_stack_free = stack_free;
        }

        uint32_t delta = 0;
        if (s_prev_total_valid) {
            for (size_t p = 0; p < s_prev_task_run_count; ++p) {
                if (s_prev_task_run[p].number == static_cast<uint32_t>(task.xTaskNumber)) {
                    delta = static_cast<uint32_t>(task.ulRunTimeCounter) - s_prev_task_run[p].run;
                    break;
                }
            }
        }
        if (std::strncmp(name, "IDLE", 4) == 0) {
            idle_delta += delta;
            continue;
        }
        if (delta > top_delta[0] || delta > top_delta[1] || delta > top_delta[2]) {
            const int pos = (delta > top_delta[0]) ? 0 : ((delta > top_delta[1]) ? 1 : 2);
            for (int k = 2; k > pos; --k) {
                top_delta[k] = top_delta[k - 1];
                diag_copy_task_name(top_name[k], sizeof(top_name[k]), top_name[k - 1]);
            }
            top_delta[pos] = delta;
            diag_copy_task_name(top_name[pos], sizeof(top_name[pos]), name);
        }
    }

    /* 保存本次采样，供下一次计算差值。 */
    s_prev_task_run_count = (filled < std::size(s_prev_task_run)) ? filled : std::size(s_prev_task_run);
    for (size_t p = 0; p < s_prev_task_run_count; ++p) {
        s_prev_task_run[p].number = static_cast<uint32_t>(status[p].xTaskNumber);
        s_prev_task_run[p].run = static_cast<uint32_t>(status[p].ulRunTimeCounter);
    }
    s_prev_total_run = total_now;
    s_prev_total_valid = true;

    char min_name[32] = "-";
    if (min_stack_name != nullptr) {
        diag_copy_task_name(min_name, sizeof(min_name), min_stack_name);
    }

    if (dt == 0) {
        /* 首次采样只有任务数量与最低栈余量，任务占用与空闲率等下一次再算。 */
        std::printf("[P4-DIAG][cpu] stage=%s task_count=%u stk_min=%s:%u\r\n",
                    stage, static_cast<unsigned>(task_count), min_name, min_stack_free);
        heap_caps_free(status);
        return;
    }

    const uint64_t capacity_us = static_cast<uint64_t>(dt) * CONFIG_FREERTOS_NUMBER_OF_CORES;
    const unsigned idle_permille = static_cast<unsigned>((idle_delta * 1000ULL) / capacity_us);
    char top_text[3][64];
    for (int k = 0; k < 3; ++k) {
        if (top_delta[k] == 0) {
            top_text[k][0] = '\0';
            continue;
        }
        const unsigned permille = static_cast<unsigned>((static_cast<uint64_t>(top_delta[k]) * 1000ULL) / capacity_us);
        std::snprintf(top_text[k], sizeof(top_text[k]), "%.23s:%u.%u%%",
                      top_name[k][0] ? top_name[k] : "?", permille / 10, permille % 10);
    }

    std::printf("[P4-DIAG][cpu] stage=%s idle_pct=%u.%u task_count=%u stk_min=%s:%u",
                stage, idle_permille / 10, idle_permille % 10,
                static_cast<unsigned>(task_count), min_name, min_stack_free);
    for (int k = 0; k < 3; ++k) {
        if (top_text[k][0] != '\0') {
            std::printf(" top%d=%s", k + 1, top_text[k]);
        }
    }
    std::printf("\r\n");
    heap_caps_free(status);
#else
    (void)stage;
#endif
}

static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:   return "POWERON";
    case ESP_RST_EXT:       return "EXT";
    case ESP_RST_SW:        return "SW";
    case ESP_RST_PANIC:     return "PANIC";
    case ESP_RST_INT_WDT:   return "INT_WDT";
    case ESP_RST_TASK_WDT:  return "TASK_WDT";
    case ESP_RST_WDT:       return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_SDIO:      return "SDIO";
    case ESP_RST_USB:       return "USB";
    case ESP_RST_JTAG:      return "JTAG";
    case ESP_RST_EFUSE:     return "EFUSE";
    case ESP_RST_PWR_GLITCH:return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP:return "CPU_LOCKUP";
    default:                return "UNKNOWN";
    }
}

/*
 * 系统级监控汇总（[P4-DIAG][sys]），供电脑端监控器解析。
 * 只读取缓存值，不会阻塞 Wi-Fi 或协处理器通信。
 */
static void log_system_diag(const char *stage)
{
    board_wifi_link_t link = {};
    board_wifi_service_get_link(&link);

    wifi_ap_record_t ap = {};
    const bool has_ap = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK);

    board_wifi_coprocessor_info_t copro = {};
    board_wifi_get_coprocessor_info(&copro);

    std::printf(
        "[P4-DIAG][sys] stage=%s int_free=%u int_largest=%u int_min=%u "
        "dma_free=%u psram_free=%u psram_largest=%u psram_min=%u "
        "wifi_link=%d rssi=%d c6_chip=%s c6_valid=%u c6_fw=%u.%u.%u uptime_ms=%llu rst=%s\r\n",
        stage,
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
        static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA)),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
        static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM)),
        static_cast<int>(link.state),
        has_ap ? static_cast<int>(ap.rssi) : -127,
        copro.chip ? copro.chip : "unknown",
        copro.valid ? 1u : 0u,
        static_cast<unsigned>(copro.major),
        static_cast<unsigned>(copro.minor),
        static_cast<unsigned>(copro.patch),
        static_cast<unsigned long long>(esp_timer_get_time() / 1000),
        reset_reason_name(esp_reset_reason()));
}

/*
 * 内存碎片低水位告警（[P4-DIAG][mem] frag_warn），供电脑端监控器解析。
 * 只在 INTERNAL 或 DMA 的最大连续块低于阈值时输出：首次越限立即打印，
 * 持续越限时最多每 60 秒打印一次，恢复正常再越限时重新立即打印。
 */
static void log_memory_frag_diag(const char *stage)
{
    constexpr size_t INT_LARGEST_WARN = 24 * 1024;
    constexpr size_t DMA_LARGEST_WARN = 16 * 1024;
    constexpr uint64_t WARN_INTERVAL_US = 60 * 1000 * 1000;

    static bool s_warned = false;
    static uint64_t s_last_warn_us = 0;

    const size_t int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t int_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    const size_t dma_free = heap_caps_get_free_size(MALLOC_CAP_DMA);
    const size_t dma_largest = heap_caps_get_largest_free_block(MALLOC_CAP_DMA);
    const bool low = (int_largest < INT_LARGEST_WARN) || (dma_largest < DMA_LARGEST_WARN);
    if (!low) {
        s_warned = false;
        return;
    }

    const uint64_t now_us = esp_timer_get_time();
    if (s_warned && (now_us - s_last_warn_us) < WARN_INTERVAL_US) {
        return;
    }
    s_warned = true;
    s_last_warn_us = now_us;

    std::printf(
        "[P4-DIAG][mem] frag_warn stage=%s int_free=%u int_largest=%u "
        "dma_free=%u dma_largest=%u psram_free=%u psram_largest=%u uptime_ms=%llu\r\n",
        stage,
        static_cast<unsigned>(int_free),
        static_cast<unsigned>(int_largest),
        static_cast<unsigned>(dma_free),
        static_cast<unsigned>(dma_largest),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
        static_cast<unsigned long long>(now_us / 1000));
}

extern "C" void app_main(void)
{
    esp_log_level_set("rpc_rsp", ESP_LOG_ERROR);
    // Its INFO log prints whole MCP requests, and initialize carries the vision bearer token.
    esp_log_level_set("esp_mcp_mgr", ESP_LOG_WARN);

    if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("app_main");
    const esp_reset_reason_t reset_reason = esp_reset_reason();
    ESP_UTILS_LOGI("Reset reason: %d (%s)", static_cast<int>(reset_reason), reset_reason_name(reset_reason));
    heap_caps_register_failed_alloc_callback(log_alloc_failure);
    ESP_UTILS_LOGI("Display ESP-Brookesia phone demo");

    lv_display_t *disp = board_display_start();
    ESP_UTILS_CHECK_NULL_EXIT(disp, "Start display failed");
    if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("display");
    board_display_backlight_off();

    /* Configure GUI lock */
    LvLock::registerCallbacks([](int timeout_ms) {
        bool locked = board_display_lock(timeout_ms);
        ESP_UTILS_CHECK_FALSE_RETURN(locked, false, "Lock failed (timeout_ms: %d)", timeout_ms);

        return true;
    }, []() {
        board_display_unlock();
        return true;
    });

    BootLoadingUi boot_loading;
    ESP_LOGI(ESP_UTILS_LOG_TAG, "Startup stage: Preparing display... (8%%)");
    // The backlight stays off until the saved brightness has been loaded below.
    apply_and_wait_for_frame(disp, [&]() {
        if (!boot_loading.create()) {
            ESP_LOGE(ESP_UTILS_LOG_TAG, "Create boot loading UI failed");
        }
    }, BOOT_FIRST_FRAME_WAIT_MS);

    BootLoadingFailureGuard boot_failure_guard(boot_loading, disp);

    refresh_boot_loading(boot_loading, "Initializing settings...", 16);
    ESP_LOGI(ESP_UTILS_LOG_TAG, "NVS initialization begin");
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(ESP_UTILS_LOG_TAG, "NVS requires erase before initialization: %s", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err != ESP_OK) {
            ESP_LOGE(ESP_UTILS_LOG_TAG, "NVS erase failed: %s", esp_err_to_name(err));
            return;
        }
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(ESP_UTILS_LOG_TAG, "NVS initialization failed: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(ESP_UTILS_LOG_TAG, "NVS initialization complete");

    // Load the persisted parameters before any app reads them. Apps can still
    // run without the service, so a failure only disables persistence.
    if (!services::StorageNVS::requestInstance().begin()) {
        ESP_LOGW(ESP_UTILS_LOG_TAG, "StorageNVS service failed to start; settings will not persist");
    }
    if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("settings");

    // The "Initializing settings..." frame was rendered above; let the panel
    // scan it out, then light the backlight at the user's saved brightness.
    vTaskDelay(pdMS_TO_TICKS(BOOT_SCANOUT_WAIT_MS));
    fade_in_backlight(apps::settings_storage::loadBrightness());

    refresh_boot_loading(boot_loading, "Mounting storage...", 20);
    err = board_spiffs_mount();
    if (err != ESP_OK) {
        ESP_LOGE(ESP_UTILS_LOG_TAG, "SPIFFS mount failed: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(ESP_UTILS_LOG_TAG, "SPIFFS mount successfully");
    if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("spiffs");

    if (ENABLE_BOOT_AUDIO) {
        refresh_boot_loading(boot_loading, "Starting audio...", 28);
        err = board_codec_init();
        if (err != ESP_OK) {
            ESP_LOGE(ESP_UTILS_LOG_TAG, "Codec initialization failed: %s", esp_err_to_name(err));
            return;
        }

        refresh_boot_loading(boot_loading, "Configuring audio...", 45);
        err = board_codec_volume_set(apps::settings_storage::loadVolume(), NULL);
        if (err != ESP_OK) {
            ESP_LOGE(ESP_UTILS_LOG_TAG, "Codec volume setup failed: %s", esp_err_to_name(err));
            return;
        }
        if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("audio_codec");
    } else {
        // 音频已关闭，保留进度文案避免开机动画停在此阶段。
        refresh_boot_loading(boot_loading, "Audio disabled...", 28);
        ESP_LOGI(ESP_UTILS_LOG_TAG, "Boot audio skipped (ENABLE_BOOT_AUDIO=false)");
        refresh_boot_loading(boot_loading, "Audio disabled...", 45);
        if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("audio_skipped");
    }

    /* Create a phone object */
    // From here on app_main needs the LVGL lock, and holds it long enough to freeze the spinner anyway.
    boot_loading.stopAnimation();
    refresh_boot_loading(boot_loading, "Building home screen...", 55);
    PhoneStartupOwner phone_owner(new (std::nothrow) Phone(disp), boot_loading, disp);
    Phone *phone = phone_owner.get();
    ESP_UTILS_CHECK_NULL_EXIT(phone, "Create phone failed");
    {
        // When operating on non-GUI tasks, should acquire a lock before operating on LVGL
        LvLockGuard gui_guard;

        // The 7B panel is fixed. Reference only its stylesheet: every stylesheet named here links its
        // wallpaper into the app image, and 1280_800 alone would overflow the factory partition.
        const int width = lv_disp_get_hor_res(disp);
        const int height = lv_disp_get_ver_res(disp);
        ESP_UTILS_CHECK_FALSE_EXIT(width == 1024 && height == 600, "Stylesheet does not match %dx%d", width, height);
        const auto &target_stylesheet = ESP_BROOKESIA_PHONE_1024_600_DARK_STYLESHEET();
        ESP_LOGI(ESP_UTILS_LOG_TAG, "Display resolution: %dx%d; stylesheet: %s", width, height, target_stylesheet.core.name);
        ESP_UTILS_CHECK_FALSE_EXIT(phone->addStylesheet(target_stylesheet), "Add display stylesheet failed");
        ESP_UTILS_CHECK_FALSE_EXIT(phone->activateStylesheet(target_stylesheet), "Activate display stylesheet failed");

        /* Begin the phone */
        ESP_UTILS_CHECK_FALSE_EXIT(phone->begin(), "Begin failed");
        boot_loading.attachToSystemLayer(disp);
        // assert(phone->getDisplay().showContainerBorder() && "Show container border failed");
    }
    if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("phone_started");

    /* Install registered apps group by group, in BOOT_APP_GROUPS order. */
    std::vector<systems::base::Manager::RegistryAppInfo> registry_apps;
    auto &app_manager = phone->getManager();
    int cruise_app_id = -1;
    const size_t group_count = std::size(BOOT_APP_GROUPS);
    for (size_t group_index = 0; group_index < group_count; ++group_index) {
        const BootAppGroup &group = BOOT_APP_GROUPS[group_index];
        refresh_boot_loading(boot_loading, group.status, group.progress);

        // Creating and installing apps builds home-screen widgets; hold the LVGL lock.
        LvLockGuard gui_guard;
        if (group_index == 0) {
            ESP_UTILS_CHECK_FALSE_EXIT(app_manager.initAppFromRegistry(registry_apps), "Init app registry failed");
        }

        auto install = [&](const std::string & name, systems::base::App * app) {
            ESP_UTILS_LOGI("Install app: %s", name.c_str());
            const int id = app_manager.installApp(app);
            const bool installed = app_manager.checkAppID_Valid(id);
            if (installed && name == "Cruise") {
                cruise_app_id = id;
            }
            return installed;
        };
        for (const char *app_name : group.apps) {
            auto it = std::find_if(registry_apps.begin(), registry_apps.end(), [app_name](const auto & info) {
                return std::get<0>(info) == app_name;
            });
            if (it == registry_apps.end()) {
                ESP_UTILS_LOGW("App %s is not registered; skip it", app_name);
                continue;
            }
            ESP_UTILS_CHECK_FALSE_EXIT(install(std::get<0>(*it), std::get<1>(*it).get()), "Install app %s failed", app_name);
            registry_apps.erase(it);
        }

        if (group_index + 1 == group_count) {
            for (const auto &[name, app] : registry_apps) {
                if (!ENABLE_CAMERA_APP && name == "Camera") {
                    ESP_LOGI(ESP_UTILS_LOG_TAG, "Skip app: %s (ENABLE_CAMERA_APP=false)", name.c_str());
                    continue;
                }
                ESP_UTILS_CHECK_FALSE_EXIT(install(name, app.get()), "Install app %s failed", name.c_str());
            }
            registry_apps.clear();
        }
    }
    if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("apps_installed");

    // Apps subscribed to Wi-Fi service events during install; start Wi-Fi last so it does not delay the UI.
    refresh_boot_loading(boot_loading, "Starting Wi-Fi...", 93);
    subscribe_wifi_status_events();
    err = board_wifi_service_init();
    if (err != ESP_OK) {
        // Keep booting without networking.
        ESP_LOGE(ESP_UTILS_LOG_TAG, "Wi-Fi service initialization failed: %s", esp_err_to_name(err));
    }
    // The service may already have an address (e.g. the init call was a no-op).
    if (board_wifi_service_is_connected()) {
        s_wifi_connected.store(true, std::memory_order_relaxed);
    }
    if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("wifi_ready");

    refresh_boot_loading(boot_loading, "Finishing setup...", 96);

    {
        LvLockGuard gui_guard;

        /* Create a timer to update the clock */
        lv_timer_t *status_timer = lv_timer_create([](lv_timer_t *t) {
            time_t now;
            struct tm timeinfo;
            Phone *phone = (Phone *)t->user_data;

            ESP_UTILS_CHECK_NULL_EXIT(phone, "Invalid phone");

            time(&now);
            localtime_r(&now, &timeinfo);

            ESP_UTILS_CHECK_FALSE_EXIT(
                phone->getDisplay().getStatusBar()->setClock(timeinfo.tm_hour, timeinfo.tm_min),
                "Refresh status bar failed"
            );

            bool connected = is_wifi_connected();
            StatusBar::WifiState wifi_state = connected ? StatusBar::WifiState::SIGNAL_3 : StatusBar::WifiState::DISCONNECTED;

            ESP_UTILS_CHECK_FALSE_EXIT(
                phone->getDisplay().getStatusBar()->setWifiIconState(wifi_state),
                "Refresh status bar failed"
            );
        }, 1000, phone);
        ESP_UTILS_CHECK_NULL_EXIT(status_timer, "Create status timer failed");

        phone_owner.release();
        boot_failure_guard.dismiss();
        // Keep the completed state visible briefly, then reveal the startup screen smoothly.
        boot_loading.finish();
        remote_start();
        if (!app_manager.checkAppID_Valid(cruise_app_id)) {
            ESP_LOGW(ESP_UTILS_LOG_TAG, "Cruise app unavailable; keep home screen");
        } else {
            const systems::base::Context::AppEventData event{
                cruise_app_id, systems::base::Context::AppEventType::START, nullptr
            };
            if (!phone->sendAppEvent(&event) ||
                app_manager.getActiveApp() != app_manager.getInstalledApp(cruise_app_id)) {
                ESP_LOGE(ESP_UTILS_LOG_TAG, "Cruise auto-start failed; keep home screen");
            }
        }
    }

    if (EXAMPLE_SHOW_MEM_INFO_LOG) log_memory_snapshot("startup_complete");
    log_system_diag("startup_complete");
    log_cpu_diag("startup_complete");

    if constexpr(EXAMPLE_SHOW_MEM_INFO) {
        esp_utils::thread_config_guard thread_config({
            .name = "mem_info",
            .stack_size = 6144,
        });
        boost::thread([ = ]() {
            size_t internal_free = 0;
            size_t internal_total = 0;
            size_t external_free = 0;
            size_t external_total = 0;

            while (1) {
                internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
                internal_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
                external_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
                external_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
                if (EXAMPLE_SHOW_MEM_INFO_LOG) {
                    log_memory_snapshot("periodic");
                    log_system_diag("periodic");
                    log_memory_frag_diag("periodic");
                    log_cpu_diag("periodic");
                    ESP_UTILS_LOGI(
                        "[MEM][periodic] mem_info_stack_free=%u bytes",
                        static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr))
                    );
                }
                {
                    LvLockGuard gui_guard;
                    ESP_UTILS_CHECK_FALSE_EXIT(
                        phone->getDisplay().getRecentsScreen()->setMemoryLabel(
                            internal_free / 1024, internal_total / 1024, external_free / 1024, external_total / 1024
                        ), "Set memory label failed"
                    );
                }

                boost::this_thread::sleep_for(boost::chrono::seconds(5));
            }
        }).detach();
    }
}
