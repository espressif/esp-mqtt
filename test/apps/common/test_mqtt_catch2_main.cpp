/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_freertos_hooks.h"
#include "esp_heap_trace.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_pthread.h"
#include "sdkconfig.h"

static_assert(CONFIG_HEAP_TRACING_STACK_DEPTH >= 8,
              "HeapCheckListener requires CONFIG_HEAP_TRACING_STACK_DEPTH >= 8 to attribute esp-mqtt callers");
static_assert(CONFIG_FREERTOS_NUMBER_OF_CORES == 2,
              "wait_for_freertos_idle_cleanup assumes dual-core ESP32");

extern "C" {
    extern const char _esp_mqtt_main_text_start[];
    extern const char _esp_mqtt_main_text_end[];
    extern const char _esp_mqtt_msg_text_start[];
    extern const char _esp_mqtt_msg_text_end[];
    extern const char _esp_mqtt_outbox_text_start[];
    extern const char _esp_mqtt_outbox_text_end[];
    extern const char _esp_mqtt_utils_text_start[];
    extern const char _esp_mqtt_utils_text_end[];
}

namespace
{

constexpr const char *TAG = "mqtt_test";
constexpr size_t TRACE_RECORDS = 1024;
constexpr uint32_t BOTH_CORES_MASK = 0x3u;
/* Round 0 ensures stopped mqtt_task instances finish vTaskDelete(NULL) and switch out;
 * rounds 1-2 guarantee a complete prvCheckTasksWaitingTermination() pass afterwards on both cores. */
constexpr int IDLE_CLEANUP_ROUNDS = 3;

TaskHandle_t s_main_task = nullptr;
std::atomic<uint32_t> s_idle_pending_mask{0};

bool on_idle_hook()
{
    const uint32_t bit = 1u << xPortGetCoreID();

    if ((s_idle_pending_mask.fetch_and(~bit, std::memory_order_acq_rel) & bit) != 0) {
        xTaskNotify(s_main_task, bit, eSetBits);
    }

    return false;
}

void wait_for_freertos_idle_cleanup()
{
    (void)xTaskNotifyStateClear(nullptr);
    (void)ulTaskNotifyValueClear(nullptr, UINT32_MAX);
    ESP_ERROR_CHECK(esp_register_freertos_idle_hook_for_cpu(on_idle_hook, 0));
    ESP_ERROR_CHECK(esp_register_freertos_idle_hook_for_cpu(on_idle_hook, 1));

    for (int round = 0; round < IDLE_CLEANUP_ROUNDS; ++round) {
        s_idle_pending_mask.store(BOTH_CORES_MASK, std::memory_order_release);

        for (uint32_t done_mask = 0; done_mask != BOTH_CORES_MASK;) {
            uint32_t notified = 0;
            xTaskNotifyWait(0, BOTH_CORES_MASK, &notified, portMAX_DELAY);
            done_mask |= (notified & BOTH_CORES_MASK);
        }
    }

    esp_deregister_freertos_idle_hook(on_idle_hook);
}

bool in_text_range(uintptr_t addr, const char *start, const char *end)
{
    return addr > reinterpret_cast<uintptr_t>(start) &&
           addr <= reinterpret_cast<uintptr_t>(end);
}

bool is_esp_mqtt_pc(const void *pc)
{
    auto addr = reinterpret_cast<uintptr_t>(pc);

    if (addr == 0) {
        return false;
    }

    const std::array<std::pair<const char *, const char *>, 4> sections = {{
            { _esp_mqtt_main_text_start, _esp_mqtt_main_text_end },
            { _esp_mqtt_msg_text_start, _esp_mqtt_msg_text_end },
            { _esp_mqtt_outbox_text_start, _esp_mqtt_outbox_text_end },
            { _esp_mqtt_utils_text_start, _esp_mqtt_utils_text_end },
        }
    };
    return std::ranges::any_of(sections, [addr](auto range) {
        return in_text_range(addr, range.first, range.second);
    });
}

bool trace_record_is_freed(const heap_trace_record_t &rec)
{
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
    return rec.freed;
#else
    return rec.freed_by[0] != nullptr;
#endif
}

bool is_esp_mqtt_record(const heap_trace_record_t &rec)
{
    if (rec.address == nullptr || trace_record_is_freed(rec)) {
        return false;
    }

    for (void *pc : rec.alloced_by) {
        if (pc == nullptr) {
            break;
        }

        if (is_esp_mqtt_pc(pc)) {
            return true;
        }
    }

    return false;
}

std::string format_leak_record(const heap_trace_record_t &rec)
{
    std::array<char, 192> buf{};
    int n = std::snprintf(buf.data(), buf.size(), "  %zu B @ %p callers:", rec.size, rec.address);

    for (void *pc : rec.alloced_by) {
        if (pc == nullptr || n <= 0 || static_cast<size_t>(n) >= buf.size()) {
            break;
        }

        n += std::snprintf(buf.data() + n, buf.size() - static_cast<size_t>(n), " %p", pc);
    }

    std::string line(buf.data());
    line.push_back('\n');
    return line;
}

class HeapCheckListener final : public Catch::EventListenerBase
{
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(Catch::TestRunInfo const &) override
    {
        s_main_task = xTaskGetCurrentTaskHandle();
        records = std::make_unique<heap_trace_record_t[]>(TRACE_RECORDS);
        ESP_ERROR_CHECK(heap_trace_init_standalone(records.get(), TRACE_RECORDS));
    }

    void testCasePartialStarting(Catch::TestCaseInfo const &info, uint64_t) override
    {
        section_depth = 0;
        max_leak_bytes = 0;

        for (auto const &tag : info.tags) {
            std::string_view sv(tag.original.data(), tag.original.size());

            if (sv.starts_with("leaks=")) {
                size_t parsed = 0;
                auto [ptr, ec] = std::from_chars(sv.data() + 6, sv.data() + sv.size(), parsed);

                if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
                    max_leak_bytes = parsed;
                }
            }
        }
    }

    void sectionStarting(Catch::SectionInfo const &) override
    {
        if (section_depth++ == 0) {
            ESP_ERROR_CHECK(heap_trace_start(HEAP_TRACE_LEAKS));
        }
    }

    void sectionEnded(Catch::SectionStats const &stats) override
    {
        if (--section_depth != 0) {
            return;
        }

        if (!stats.assertions.allOk()) {
            (void)heap_trace_stop();
            return;
        }

        ESP_ERROR_CHECK(heap_trace_alloc_pause());

        if (heap_trace_get_count() > 0) {
            wait_for_freertos_idle_cleanup();
        }

        ESP_ERROR_CHECK(heap_trace_stop());
        heap_trace_summary_t summary = {};
        ESP_ERROR_CHECK(heap_trace_summary(&summary));
        INFO("heap_trace high_water_mark=" << summary.high_water_mark << " capacity=" << summary.capacity);
        CHECK(!summary.has_overflowed);
        size_t leaked_bytes = 0;
        std::string report;

        for (size_t i = 0; i < summary.count; ++i) {
            heap_trace_record_t rec = {};

            if (heap_trace_get(i, &rec) == ESP_OK && is_esp_mqtt_record(rec)) {
                leaked_bytes += rec.size;
                report += format_leak_record(rec);
            }
        }

        INFO("esp_mqtt leaked allocations:\n" << report);
        CHECK(leaked_bytes <= max_leak_bytes);
    }

private:
    std::unique_ptr<heap_trace_record_t[]> records;
    size_t max_leak_bytes{0};
    int section_depth{0};
};

} // namespace

CATCH_REGISTER_LISTENER(HeapCheckListener)

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "Starting Catch2 target tests");
    /* Run Catch2 in a pthread so pthread_self() and std::jthread work in tests. */
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.thread_name = "catch2_main";
    cfg.stack_size = 16384;
    cfg.prio = uxTaskPriorityGet(nullptr);
    cfg.pin_to_core = tskNO_AFFINITY;
    ESP_ERROR_CHECK(esp_pthread_set_cfg(&cfg));
    std::thread([]() {
        std::array<const char *, 4> argv = { "mqtt_target_tests", "--order", "decl", nullptr };
        (void)Catch::Session().run(static_cast<int>(argv.size() - 1), argv.data());
    }).detach();
}
