/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "esp_transport.h"
#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <net/if.h>
#include <rapidcheck.h>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "mqtt_client.h"
#include "mqtt5_client.h"
#include "test_log_intercept.hpp"
#include "test_log_matchers.hpp"
extern "C" {
#include "Mockesp_event.h"
#include "Mockesp_transport.h"
#include "Mockesp_transport_ssl.h"
#include "Mockesp_transport_tcp.h"
#include "Mockesp_transport_ws.h"
#include "Mockevent_groups.h"
#include "Mockqueue.h"
#include "Mocktask.h"
#include "esp_log.h"
#if __has_include("Mockidf_additions.h")
    /* Some functions were moved from "task.h" to "idf_additions.h" */
#include "Mockidf_additions.h"
#endif
#include "Mockesp_timer.h"
#include "mqtt_msg.h"
#ifdef CONFIG_MQTT_PROTOCOL_5
#include "mqtt5_msg.h"
#endif
    void test_mqtt_client_enter_reconnect_wait(esp_mqtt_client_handle_t client);
    void test_mqtt_client_set_connected(esp_mqtt_client_handle_t client, esp_transport_handle_t transport);
    void test_mqtt_client_set_last_message_id(esp_mqtt_client_handle_t client, uint16_t id);
    /*
     * The following functions are not directly called but the generation of them
     * from cmock is broken, so we need to define them here.
     */
    esp_err_t esp_tls_get_and_clear_last_error(esp_tls_error_handle_t h,
                                               int *esp_tls_code,
                                               int *esp_tls_flags)
    {
        return ESP_OK;
    }
}

static std::string build_uri(std::string_view scheme, std::string_view host,
                             const uint16_t *port, std::string_view path = {},
                             std::string_view query = {},
                             std::string_view user_info = {})
{
    std::string uri{scheme};
    uri += "://";

    if (!user_info.empty()) {
        uri += user_info;
        uri += "@";
    }

    uri += host;

    if (port) {
        uri += ":";
        uri += std::to_string(*port);
    }

    if (!path.empty()) {
        uri += "/";
        uri += path;
    }

    if (!query.empty()) {
        uri += "?";
        uri += query;
    }

    return uri;
}

using unique_mqtt_client =
    std::unique_ptr < std::remove_pointer_t<esp_mqtt_client_handle_t>,
    decltype([](esp_mqtt_client_handle_t client)
{
    esp_mqtt_client_destroy(client);
}) >;

static BaseType_t create_fake_task(TaskFunction_t, const char *const, const uint32_t,
                                   void *const, UBaseType_t, TaskHandle_t *const created_task,
                                   const BaseType_t, int)
{
    static int fake_task_storage;
    *created_task = reinterpret_cast<TaskHandle_t>(&fake_task_storage);
    return pdTRUE;
}

static BaseType_t fail_to_create_fake_task(TaskFunction_t, const char *const, const uint32_t,
                                           void *const, UBaseType_t, TaskHandle_t *const,
                                           const BaseType_t, int)
{
    return pdFALSE;
}

struct stop_wake_trace_t {
    EventGroupHandle_t event_group;
    int phase;
    bool invalid_call;
};

static stop_wake_trace_t stop_wake_trace;
static std::vector<uint8_t> last_written_packet;

static int capture_last_packet_write(esp_transport_handle_t, const char *buffer,
                                     int len, int, int)
{
    last_written_packet.assign(reinterpret_cast<const uint8_t *>(buffer),
                               reinterpret_cast<const uint8_t *>(buffer) + len);
    return len;
}

static uint16_t wire_packet_id(std::vector<uint8_t> &packet, bool is_mqtt5)
{
#ifdef CONFIG_MQTT_PROTOCOL_5

    if (is_mqtt5) {
        return mqtt5_get_id(packet.data(), packet.size());
    }

#else
    (void)is_mqtt5;
#endif
    return mqtt_get_id(packet.data(), packet.size());
}

static EventBits_t track_event_group_set_bits(EventGroupHandle_t event_group,
                                              EventBits_t bits, int)
{
    static constexpr EventBits_t stop_req_bit = 1U << 3;

    if (event_group != stop_wake_trace.event_group || bits != stop_req_bit ||
            stop_wake_trace.phase != 0) {
        stop_wake_trace.invalid_call = true;
    }

    stop_wake_trace.phase = 1;
    return bits;
}

static EventBits_t track_event_group_wait_bits(EventGroupHandle_t event_group,
                                               EventBits_t bits, BaseType_t clear_on_exit,
                                               BaseType_t wait_for_all, TickType_t ticks_to_wait,
                                               int)
{
    static constexpr EventBits_t stopped_bit = 1U << 0;

    if (event_group != stop_wake_trace.event_group || bits != stopped_bit ||
            clear_on_exit || !wait_for_all || ticks_to_wait != portMAX_DELAY ||
            stop_wake_trace.phase != 1) {
        stop_wake_trace.invalid_call = true;
    }

    stop_wake_trace.phase = 2;
    return stopped_bit;
}

/* esp_mqtt_client_init creates api_lock, outbox_lock and (with MQTT 5 enabled) mqtt5_state_lock in this order. */
enum tracked_lock { API_LOCK, OUTBOX_LOCK, MQTT5_STATE_LOCK, TRACKED_LOCK_COUNT };

struct lock_trace_t {
    std::array<int, TRACKED_LOCK_COUNT> storage;
    int created;
    std::array<int, TRACKED_LOCK_COUNT> held;
    std::vector<tracked_lock> taken;
};

static lock_trace_t lock_trace;

static tracked_lock lock_index(QueueHandle_t mutex)
{
    return static_cast<tracked_lock>(reinterpret_cast<int *>(mutex) - lock_trace.storage.data());
}

static QueueHandle_t create_tracked_mutex(const uint8_t, int)
{
#ifdef CONFIG_MQTT_PROTOCOL_5
    constexpr int locks_per_client = TRACKED_LOCK_COUNT;
#else
    constexpr int locks_per_client = MQTT5_STATE_LOCK;
#endif
    return reinterpret_cast<QueueHandle_t>(&lock_trace.storage[lock_trace.created++ % locks_per_client]);
}

static BaseType_t take_tracked_mutex(QueueHandle_t mutex, TickType_t, int)
{
    lock_trace.taken.push_back(lock_index(mutex));
    lock_trace.held[lock_index(mutex)]++;
    return pdTRUE;
}

static BaseType_t give_tracked_mutex(QueueHandle_t mutex, int)
{
    lock_trace.held[lock_index(mutex)]--;
    return pdTRUE;
}

static bool no_lock_held()
{
    return std::ranges::all_of(lock_trace.held, [](int depth) {
        return depth == 0;
    });
}

SCENARIO("MQTT Client Operation")
{
    // Set expectations for the mocked calls.
    int transport_list = 0;
    int transport = 0;
    int event_group = 0;
    lock_trace = {};
    esp_timer_get_time_IgnoreAndReturn(0);
    xQueueTakeMutexRecursive_Stub(take_tracked_mutex);
    xQueueGiveMutexRecursive_Stub(give_tracked_mutex);
    xQueueCreateMutex_Stub(create_tracked_mutex);
    xEventGroupCreate_IgnoreAndReturn(
        reinterpret_cast<EventGroupHandle_t>(&event_group));
    esp_transport_list_init_IgnoreAndReturn(
        reinterpret_cast<esp_transport_list_handle_t>(&transport_list));
    esp_transport_tcp_init_IgnoreAndReturn(
        reinterpret_cast<esp_transport_handle_t>(&transport));
    esp_transport_ssl_init_IgnoreAndReturn(
        reinterpret_cast<esp_transport_handle_t>(&transport));
    esp_transport_ws_init_IgnoreAndReturn(
        reinterpret_cast<esp_transport_handle_t>(&transport));
    esp_transport_ws_set_subprotocol_IgnoreAndReturn(ESP_OK);
    esp_transport_list_add_IgnoreAndReturn(ESP_OK);
    esp_transport_set_default_port_IgnoreAndReturn(ESP_OK);
    esp_event_loop_create_IgnoreAndReturn(ESP_OK);
    esp_transport_list_destroy_IgnoreAndReturn(ESP_OK);
    esp_transport_destroy_IgnoreAndReturn(ESP_OK);
    vEventGroupDelete_Ignore();
    vQueueDelete_Ignore();
    GIVEN("An a minimal config") {
        static constexpr std::array<char, 36> char_set = {
            'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n',
            'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z', '0', '1',
            '2', '3', '4', '5', '6', '7', '8', '9',
        };
        esp_mqtt_client_config_t config{};
        config.broker.address.uri = "mqtt://1.1.1.1";
        xTaskCreatePinnedToCore_ExpectAnyArgsAndReturn(pdTRUE);
        SECTION("Client with minimal config") {
            auto client = unique_mqtt_client{esp_mqtt_client_init(&config)};
            REQUIRE(client != nullptr);
            SECTION("User will set a new uri") {
                using namespace test::esp_log::matchers;
                esp_log_level_set("mqtt_client", ESP_LOG_DEBUG);
                test::esp_log::Capture log;
                SECTION("User set a correct URI") {
                    REQUIRE(esp_mqtt_client_set_uri(
                                client.get(), "mqtt://example.com/valid") == ESP_OK);
                    REQUIRE_THAT(log, HasMessageIn("mqtt_client",
                                                   "config_uri=mqtt://example.com/valid"));
                }
                SECTION("Incorrect URI from user leaves config unchanged") {
                    REQUIRE(esp_mqtt_client_set_uri(
                                client.get(),
                                "invalid string that is not a url") == ESP_FAIL);
                    REQUIRE_THAT(log, HasErrorIn("mqtt_client",
                                                 "Error parse uri"));
                    REQUIRE(esp_mqtt_client_set_uri(client.get(),
                                                    "mqtt://1.1.1.1") == ESP_OK);
                    REQUIRE_THAT(log, HasMessageIn("mqtt_client",
                                                   "config_uri=mqtt://1.1.1.1"));
                }
                SECTION("set_uri stores complete URI with all components") {
                    const char *full_uri =
                        "mqtts://user:pass@broker.local:8883/topic?opt=1";
                    REQUIRE(esp_mqtt_client_set_uri(client.get(),
                                                    full_uri) == ESP_OK);
                    REQUIRE_THAT(log, HasMessageIn("mqtt_client",
                                                   std::string{"config_uri="} + full_uri));
                }
                SECTION("set_uri value survives round-trip through set_config "
                        "without uri") {
                    static constexpr std::array schemes = {"mqtt", "mqtts",
                                                           "ws", "wss"
                                                          };
                    rc::check("set_uri then set_config(no uri) preserves URI",
                    [&] {
                        auto char_gen = rc::gen::elementOf(char_set);
                        auto scheme = *rc::gen::elementOf(schemes);
                        auto host = *rc::gen::container<std::string>(
                            *rc::gen::inRange<int>(1, 20), char_gen).as("host");
                        auto path = *rc::gen::container<std::string>(
                            *rc::gen::inRange<int>(0, 10), char_gen).as("path");
                        auto port = *rc::gen::maybe(
                            rc::gen::inRange<uint16_t>(1, 65535)).as("port");
                        std::string uri = build_uri(scheme, host,
                                                    port ? &*port : nullptr, path);

                        log.clear();
                        RC_ASSERT(esp_mqtt_client_set_uri(client.get(),
                                                          uri.c_str()) == ESP_OK);
                        RC_ASSERT(log.contains("mqtt_client",
                        std::string{"config_uri="} + uri));

                        // set_config without a uri must not revert the stored URI
                        esp_mqtt_client_config_t no_uri_cfg{};
                        no_uri_cfg.credentials.client_id = "round-trip-id";
                        RC_ASSERT(esp_mqtt_set_config(client.get(),
                                                      &no_uri_cfg) == ESP_OK);

                        log.clear();
                        RC_ASSERT(esp_mqtt_client_set_uri(client.get(),
                                                          uri.c_str()) == ESP_OK);
                        RC_ASSERT(log.contains("mqtt_client",
                                               std::string{"config_uri="} + uri));
                    });
                }
                SECTION("set_config with new uri replaces the previous set_uri "
                        "value") {
                    static constexpr std::array schemes = {"mqtt", "mqtts",
                                                           "ws", "wss"
                                                          };
                    rc::check("set_config with URI overrides previous set_uri",
                    [&] {
                        auto char_gen = rc::gen::elementOf(char_set);
                        auto scheme1 = *rc::gen::elementOf(schemes);
                        auto host1 = *rc::gen::container<std::string>(
                            *rc::gen::inRange<int>(1, 16), char_gen).as("host1");
                        auto scheme2 = *rc::gen::elementOf(schemes);
                        auto host2 = *rc::gen::container<std::string>(
                            *rc::gen::inRange<int>(1, 16), char_gen).as("host2");
                        std::string first = build_uri(scheme1, host1, nullptr);
                        std::string second = build_uri(scheme2, host2, nullptr);
                        RC_PRE(first != second);

                        RC_ASSERT(esp_mqtt_client_set_uri(client.get(),
                                                          first.c_str()) == ESP_OK);
                        log.clear();
                        esp_mqtt_client_config_t new_cfg{};
                        new_cfg.broker.address.uri = second.c_str();
                        RC_ASSERT(esp_mqtt_set_config(client.get(),
                                                      &new_cfg) == ESP_OK);
                        RC_ASSERT(log.contains("mqtt_client",
                                               std::string{"config_uri="} + second));
                        RC_ASSERT(!log.contains("mqtt_client",
                                                std::string{"config_uri="} + first));
                    });
                }
                SECTION("set_config called repeatedly is safe") {
                    REQUIRE(esp_mqtt_set_config(client.get(), &config) == ESP_OK);
                    REQUIRE(esp_mqtt_set_config(client.get(), &config) == ESP_OK);
                    REQUIRE_THAT(log, HasMessageIn("mqtt_client",
                                                   "config_uri=mqtt://1.1.1.1"));
                }
                SECTION("URI with percent-encoded user_info is accepted") {
                    REQUIRE(esp_mqtt_client_set_uri(
                                client.get(),
                                "mqtt://user:p%40ss@broker.local") == ESP_OK);
                }
                SECTION("URI with invalid percent-encoded password returns "
                        "ESP_FAIL and leaves config unchanged") {
                    REQUIRE(esp_mqtt_client_set_uri(client.get(),
                                                    "mqtt://changed.host") == ESP_OK);
                    log.clear();
                    REQUIRE(esp_mqtt_client_set_uri(
                                client.get(),
                                "mqtt://user:p%ZZ@broker.local") == ESP_FAIL);
                    // The failed call must not have modified config
                    REQUIRE_FALSE(log.contains("mqtt_client",
                                               "config_uri=mqtt://user"));
                    // Client remains usable (lock not leaked)
                    REQUIRE(esp_mqtt_client_set_uri(
                                client.get(),
                                "mqtt://recovery.broker") == ESP_OK);
                    REQUIRE_THAT(log, HasMessageIn("mqtt_client",
                                                   "config_uri=mqtt://recovery.broker"));
                }
                SECTION("URI with invalid percent-encoded username returns "
                        "ESP_FAIL and leaves config unchanged") {
                    REQUIRE(esp_mqtt_client_set_uri(client.get(),
                                                    "mqtt://changed.host") == ESP_OK);
                    log.clear();
                    REQUIRE(esp_mqtt_client_set_uri(
                                client.get(),
                                "mqtt://us%XYer:pass@broker.local") == ESP_FAIL);
                    REQUIRE_FALSE(log.contains("mqtt_client",
                                               "config_uri=mqtt://us"));
                    REQUIRE(esp_mqtt_client_set_uri(
                                client.get(),
                                "mqtt://recovery2.broker") == ESP_OK);
                    REQUIRE_THAT(log, HasMessageIn("mqtt_client",
                                                   "config_uri=mqtt://recovery2.broker"));
                }
            }
            SECTION("Any well-formed URI is accepted") {
                esp_log_level_set("mqtt_client", ESP_LOG_DEBUG);
                static constexpr std::array schemes = {"mqtt", "mqtts",
                                                       "ws", "wss"
                                                      };
                test::esp_log::Capture log;
                rc::check("esp_mqtt_client_set_uri accepts well-formed URIs", [&] {
                    auto char_gen = rc::gen::elementOf(char_set);
                    auto scheme = *rc::gen::elementOf(schemes);
                    auto host = *rc::gen::container<std::string>(
                        *rc::gen::inRange<int>(1, 33), char_gen)
                    .as("host");
                    auto path = *rc::gen::container<std::string>(
                        *rc::gen::inRange<int>(0, 17), char_gen)
                    .as("path");
                    auto query = *rc::gen::container<std::string>(
                        *rc::gen::inRange<int>(0, 17), char_gen)
                    .as("query");
                    auto port =
                    *rc::gen::maybe(rc::gen::inRange<uint16_t>(1, 65535)).as("port");
                    std::string uri =
                    build_uri(scheme, host, port ? &*port : nullptr, path, query);

                    log.clear();
                    RC_ASSERT(esp_mqtt_client_set_uri(client.get(), uri.c_str()) ==
                              ESP_OK);
                    RC_ASSERT(
                    log.contains("mqtt_client", std::string{"config_uri="} + uri));
                });
            }
            SECTION("User set interface to use") {
                struct ifreq if_name = {};
                strncpy(if_name.ifr_name, "custom", IFNAMSIZ - 1);
                if_name.ifr_name[IFNAMSIZ - 1] = '\0';
                config.network.if_name = &if_name;
                SECTION("Client is not started") {
                    REQUIRE(esp_mqtt_set_config(client.get(), &config) == ESP_OK);
                }
            }
            SECTION("After Start Client Is Cleanly destroyed") {
                esp_log_level_set("mqtt_client", ESP_LOG_DEBUG);
                test::esp_log::Capture log;
                REQUIRE(esp_mqtt_client_start(client.get()) == ESP_OK);
                using namespace test::esp_log::matchers;
                REQUIRE_THAT(log, HasMessageIn("mqtt_client", "Core selection"));
                // Only need to start the client, destroy is called automatically at the
                // end of scope
            }
            SECTION("Stop wakes a client waiting to reconnect") {
                /* The host build does not run esp_mqtt_task. This checks the signal
                 * stop() publishes, which is the bit that wait waits on, and that
                 * the signal is not the reconnect request. */
                test_mqtt_client_enter_reconnect_wait(client.get());
                stop_wake_trace = {
                    reinterpret_cast<EventGroupHandle_t>(&event_group), 0, false
                };
                xTaskGetCurrentTaskHandle_IgnoreAndReturn(nullptr);
                xEventGroupSetBits_Stub(track_event_group_set_bits);
                xEventGroupWaitBits_Stub(track_event_group_wait_bits);
                REQUIRE(esp_mqtt_client_stop(client.get()) == ESP_OK);
                REQUIRE(stop_wake_trace.phase == 2);
                REQUIRE_FALSE(stop_wake_trace.invalid_call);
            }
            SECTION("get_state reports client lifecycle correctly") {
                SECTION("returns NOT_INITIALIZED for null handle") {
                    REQUIRE(esp_mqtt_client_get_state(nullptr) ==
                            MQTT_CLIENT_STATE_NOT_INITIALIZED);
                }
                SECTION("returns NOT_STARTED before esp_mqtt_client_start is called") {
                    REQUIRE(esp_mqtt_client_get_state(client.get()) ==
                            MQTT_CLIENT_STATE_NOT_STARTED);
                }
                SECTION("returns CONNECTING after start, not NOT_STARTED") {
                    /* After start the task handle is non-NULL but the task never
                     * runs in the mock environment, so client->state stays at
                     * MQTT_STATE_INIT (=0 from calloc). This is precisely the
                     * condition that was buggy: get_state must return
                     * MQTT_CLIENT_STATE_CONNECTING, not MQTT_CLIENT_STATE_NOT_STARTED.
                     *
                     * Use Stub (not ExpectAnyArgs) so the fake task handle is set
                     * regardless of any stale expectations queued by sibling sections. */
                    xTaskCreatePinnedToCore_Stub(create_fake_task);
                    REQUIRE(esp_mqtt_client_start(client.get()) == ESP_OK);
                    auto state = esp_mqtt_client_get_state(client.get());
                    REQUIRE(state == MQTT_CLIENT_STATE_CONNECTING);
                    REQUIRE(state != MQTT_CLIENT_STATE_NOT_STARTED);
                }
                SECTION("returns NOT_STARTED when task creation fails") {
                    xTaskCreatePinnedToCore_Stub(fail_to_create_fake_task);
                    REQUIRE(esp_mqtt_client_start(client.get()) == ESP_FAIL);
                    REQUIRE(esp_mqtt_client_get_state(client.get()) ==
                            MQTT_CLIENT_STATE_NOT_STARTED);
                }
            }
            SECTION("enqueue stores a complete preallocated packet") {
                std::string payload(2048, 'x');
                int id = esp_mqtt_client_enqueue(client.get(), "test/owned",
                                                 payload.data(), payload.size(),
                                                 1, 0, true);
                REQUIRE(id > 0);
                REQUIRE(esp_mqtt_client_get_outbox_size(client.get()) >
                        static_cast<int>(payload.size()));
            }
            SECTION("QoS 1 publish larger than the buffer stores one complete packet") {
                std::string payload(4096, 'x');
                int id = esp_mqtt_client_publish(client.get(), "t/big", payload.data(),
                                                 payload.size(), 1, 0);
                REQUIRE(id > 0);
                const int expected_size = static_cast<int>(mqtt_msg_publish_required_size("t/big", payload.size(), 1));
                REQUIRE(esp_mqtt_client_get_outbox_size(client.get()) == expected_size);
                REQUIRE(esp_mqtt_client_publish(client.get(), "t/big", payload.data(),
                                                payload.size(), 0, 0) == -1);
                REQUIRE(esp_mqtt_client_get_outbox_size(client.get()) == expected_size);
            }
            SECTION("client packet IDs remain sequential") {
                esp_transport_write_Stub(capture_last_packet_write);
                test_mqtt_client_set_connected(
                    client.get(), reinterpret_cast<esp_transport_handle_t>(&transport));
                int first = esp_mqtt_client_enqueue(client.get(), "t", "one",
                                                    0, 1, 0, true);
                int second = esp_mqtt_client_publish(client.get(), "t", "two",
                                                     0, 2, 0);
                REQUIRE(first > 0);
                REQUIRE(second > 0);
#if CONFIG_MQTT_MSG_ID_INCREMENTAL
                REQUIRE(first == 1);
                REQUIRE(second == 2);
                REQUIRE(wire_packet_id(last_written_packet, false) == 2);
                REQUIRE(esp_mqtt_client_subscribe_single(client.get(), "t", 1) == 3);
                REQUIRE(wire_packet_id(last_written_packet, false) == 3);
                REQUIRE(esp_mqtt_client_unsubscribe(client.get(), "t") == 4);
                REQUIRE(wire_packet_id(last_written_packet, false) == 4);
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "t", "qos0",
                                                0, 0, 0, true) == 0);
                REQUIRE(esp_mqtt_client_publish(client.get(), "t", "qos0",
                                                0, 0, 0) == 0);
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "t", "five",
                                                0, 1, 0, true) == 5);
                esp_mqtt_client_config_t reconfig = config;
                reconfig.buffer.size = 512;
                REQUIRE(esp_mqtt_set_config(client.get(), &reconfig) == ESP_OK);
                REQUIRE(esp_mqtt_client_publish(client.get(), "t", "six",
                                                0, 1, 0) == 6);
                REQUIRE(wire_packet_id(last_written_packet, false) == 6);
                auto other_client = unique_mqtt_client{esp_mqtt_client_init(&config)};
                REQUIRE(other_client != nullptr);
                REQUIRE(esp_mqtt_client_enqueue(other_client.get(), "t", "other",
                                                0, 1, 0, true) == 1);
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "t", "seven",
                                                0, 1, 0, true) == 7);
                test_mqtt_client_set_last_message_id(client.get(), 0xFFFEU);
                REQUIRE(esp_mqtt_client_publish(client.get(), "t", "max",
                                                0, 1, 0) == 0xFFFF);
                REQUIRE(wire_packet_id(last_written_packet, false) == 0xFFFFU);
                REQUIRE(esp_mqtt_client_publish(client.get(), "t", "wrapped",
                                                0, 1, 0) == 1);
                REQUIRE(wire_packet_id(last_written_packet, false) == 1U);
                REQUIRE(esp_mqtt_client_subscribe_single(client.get(), "t", 1) == 2);
                REQUIRE(wire_packet_id(last_written_packet, false) == 2U);
                REQUIRE(rc::check("incremental packet IDs follow wrap-skipping state machine across operations and protocols",
                [&] {
#ifdef CONFIG_MQTT_PROTOCOL_5
                    const bool use_mqtt5 = *rc::gen::arbitrary<bool>();
#else
                    const bool use_mqtt5 = false;
#endif
                    esp_mqtt_client_config_t iter_cfg{};
                    iter_cfg.broker.address.uri = "mqtt://1.1.1.1";

                    if (use_mqtt5)
                    {
                        iter_cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
                    }

                    auto iter_client = unique_mqtt_client{esp_mqtt_client_init(&iter_cfg)};
                    const bool client_is_valid = iter_client != nullptr;
                    RC_ASSERT(client_is_valid);
                    test_mqtt_client_set_connected(
                        iter_client.get(), reinterpret_cast<esp_transport_handle_t>(&transport));

                    uint16_t expected_last = static_cast<uint16_t>(*rc::gen::oneOf(
                                                                       rc::gen::just(0U),
                                                                       rc::gen::inRange(0xFFFDU, 0x10000U),
                                                                       rc::gen::inRange(0U, 0x10000U)));
                    test_mqtt_client_set_last_message_id(iter_client.get(), expected_last);
                    const auto advance_expected = [&expected_last]() -> uint16_t {
                        expected_last = (expected_last == 0xFFFFU)
                        ? uint16_t{1}
: static_cast<uint16_t>(expected_last + 1U);
                        return expected_last;
                    };

                    const int steps = *rc::gen::inRange(4, 20);

                    for (int step = 0; step < steps; ++step)
                    {
                        const int op = *rc::gen::inRange(0, 7);

                        switch (op) {
                        case 0:
                            RC_ASSERT(esp_mqtt_client_enqueue(iter_client.get(), "t", "x",
                                                              1, 0, 0, true) == 0);
                            break;

                        case 1:
                            RC_ASSERT(esp_mqtt_client_publish(iter_client.get(), "t", "x",
                                                              1, 0, 0) == 0);
                            break;

                        case 2: {
                            const int qos = *rc::gen::inRange(1, 3);
                            const uint16_t exp = advance_expected();
                            RC_ASSERT(esp_mqtt_client_enqueue(iter_client.get(), "t", "x",
                                                              1, qos, 0, true) == static_cast<int>(exp));
                            break;
                        }

                        case 3: {
                            const int qos = *rc::gen::inRange(1, 3);
                            const uint16_t exp = advance_expected();
                            last_written_packet.clear();
                            RC_ASSERT(esp_mqtt_client_publish(iter_client.get(), "t", "x",
                                                              1, qos, 0) == static_cast<int>(exp));
                            RC_ASSERT(wire_packet_id(last_written_packet, use_mqtt5) == exp);
                            break;
                        }

                        case 4: {
                            const int qos = *rc::gen::inRange(0, 3);
                            const uint16_t exp = advance_expected();
                            last_written_packet.clear();
                            RC_ASSERT(esp_mqtt_client_subscribe_single(iter_client.get(), "t",
                                                                       qos) == static_cast<int>(exp));
                            RC_ASSERT(wire_packet_id(last_written_packet, use_mqtt5) == exp);
                            break;
                        }

                        case 5: {
                            const uint16_t exp = advance_expected();
                            last_written_packet.clear();
                            RC_ASSERT(esp_mqtt_client_unsubscribe(iter_client.get(),
                                                                  "t") == static_cast<int>(exp));
                            RC_ASSERT(wire_packet_id(last_written_packet, use_mqtt5) == exp);
                            break;
                        }

                        default: {
                            esp_mqtt_client_config_t next_cfg = iter_cfg;
                            next_cfg.buffer.size = *rc::gen::inRange(256, 769);
                            RC_ASSERT(esp_mqtt_set_config(iter_client.get(), &next_cfg) == ESP_OK);
                            break;
                        }
                        }
                    }
                }));
#endif
            }
            SECTION("outbox limit enforces required buffer size before allocation") {
                esp_transport_write_Stub(capture_last_packet_write);
                test_mqtt_client_set_connected(
                    client.get(), reinterpret_cast<esp_transport_handle_t>(&transport));
                const size_t single_msg_size = mqtt_msg_publish_required_size("t", 1, 1);
                config.outbox.limit = single_msg_size;
                REQUIRE(esp_mqtt_set_config(client.get(), &config) == ESP_OK);
                int first_id = esp_mqtt_client_enqueue(client.get(), "t", "x",
                                                       0, 1, 0, true);
                REQUIRE(first_id > 0);
                REQUIRE(esp_mqtt_client_get_outbox_size(client.get()) ==
                        static_cast<int>(single_msg_size));
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "t", "x",
                                                0, 1, 0, true) == -2);
                REQUIRE(esp_mqtt_client_publish(client.get(), "t", "x",
                                                1, 1, 0) == -2);
                esp_mqtt_topic_t topics[] = {
                    {.filter = "t/1", .qos = 1},
                    {.filter = "t/2", .qos = 1},
                };
                REQUIRE(esp_mqtt_client_subscribe_single(client.get(), "t", 1) == -2);
                REQUIRE(esp_mqtt_client_subscribe_multiple(client.get(), topics, 2) == -2);
                REQUIRE(esp_mqtt_client_get_outbox_size(client.get()) ==
                        static_cast<int>(single_msg_size));
#if CONFIG_MQTT_MSG_ID_INCREMENTAL
                config.outbox.limit = 0;
                REQUIRE(esp_mqtt_set_config(client.get(), &config) == ESP_OK);
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "t", "x",
                                                0, 1, 0, true) == first_id + 1);
#endif
            }
            SECTION("subscribe_multiple rejects topic list exceeding outbox limit on empty outbox") {
                esp_transport_write_Stub(capture_last_packet_write);
                test_mqtt_client_set_connected(
                    client.get(), reinterpret_cast<esp_transport_handle_t>(&transport));
                esp_mqtt_topic_t topics[] = {
                    {.filter = "topic/one/filter", .qos = 1},
                    {.filter = "topic/two/filter", .qos = 1},
                };
                const size_t sub_size = mqtt_msg_subscribe_required_size(topics, 2);
                REQUIRE(sub_size > 16);
                config.outbox.limit = 16;
                REQUIRE(esp_mqtt_set_config(client.get(), &config) == ESP_OK);
                REQUIRE(esp_mqtt_client_subscribe_multiple(client.get(), topics, 2) == -2);
                REQUIRE(esp_mqtt_client_get_outbox_size(client.get()) == 0);
#if CONFIG_MQTT_MSG_ID_INCREMENTAL
                config.outbox.limit = sub_size;
                REQUIRE(esp_mqtt_set_config(client.get(), &config) == ESP_OK);
                REQUIRE(esp_mqtt_client_subscribe_multiple(client.get(), topics, 2) == 1);
                REQUIRE(esp_mqtt_client_get_outbox_size(client.get()) ==
                        static_cast<int>(sub_size));
#endif
            }
            SECTION("unsubscribe ignores outbox limit") {
                esp_transport_write_Stub(capture_last_packet_write);
                test_mqtt_client_set_connected(
                    client.get(), reinterpret_cast<esp_transport_handle_t>(&transport));
                const size_t single_msg_size = mqtt_msg_publish_required_size("t", 1, 1);
                config.outbox.limit = single_msg_size;
                REQUIRE(esp_mqtt_set_config(client.get(), &config) == ESP_OK);
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "t", "x",
                                                0, 1, 0, true) > 0);
                REQUIRE(esp_mqtt_client_get_outbox_size(client.get()) ==
                        static_cast<int>(single_msg_size));
                REQUIRE(esp_mqtt_client_subscribe_single(client.get(), "t", 1) == -2);
                REQUIRE(esp_mqtt_client_unsubscribe(client.get(), "t") > 0);
                REQUIRE(esp_mqtt_client_get_outbox_size(client.get()) >
                        static_cast<int>(single_msg_size));
            }
            SECTION("enqueue takes only the outbox lock") {
                const size_t single_msg_size = mqtt_msg_publish_required_size("t", 1, 1);
                config.outbox.limit = single_msg_size;
                REQUIRE(esp_mqtt_set_config(client.get(), &config) == ESP_OK);
                lock_trace.taken.clear();
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "t", "x",
                                                0, 1, 0, true) > 0);
                REQUIRE(lock_trace.taken == std::vector{OUTBOX_LOCK, OUTBOX_LOCK});
                lock_trace.taken.clear();
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "t", "x",
                                                0, 1, 0, true) == -2);
                REQUIRE(lock_trace.taken == std::vector{OUTBOX_LOCK});
                REQUIRE(no_lock_held());
            }
            SECTION("publish takes the outbox lock inside the API lock") {
                lock_trace.taken.clear();
                REQUIRE(esp_mqtt_client_publish(client.get(), "t", "x", 0, 1, 0) > 0);
                REQUIRE(lock_trace.taken.front() == API_LOCK);
                REQUIRE(std::ranges::find(lock_trace.taken, OUTBOX_LOCK) != lock_trace.taken.end());
                REQUIRE(no_lock_held());
            }
            SECTION("publish and enqueue reject invalid payload and empty topic") {
                REQUIRE(esp_mqtt_client_publish(client.get(), "t", nullptr, 4, 0, 0) == -1);
                REQUIRE(esp_mqtt_client_publish(client.get(), "", "x", 1, 1, 0) == -1);
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "", "x", 1, 1, 0, true) == -1);
                REQUIRE(esp_mqtt_client_enqueue(client.get(), "t", nullptr, 4, 1, 0, true) == -1);
                esp_mqtt_topic_t topic = {.filter = "t", .qos = 0};
                REQUIRE(esp_mqtt_client_subscribe_multiple(client.get(), nullptr, 1) == -1);
                REQUIRE(esp_mqtt_client_subscribe_multiple(client.get(), &topic, 0) == -1);
            }
        }
#ifdef CONFIG_MQTT_PROTOCOL_5
        SECTION("enqueue includes MQTT 5 publish properties in the wire size") {
            config.session.protocol_ver = MQTT_PROTOCOL_V_5;
            auto mqtt5_client = unique_mqtt_client{esp_mqtt_client_init(&config)};
            REQUIRE(mqtt5_client != nullptr);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 1, 0, true) > 0);
            int size_without = esp_mqtt_client_get_outbox_size(mqtt5_client.get());
            esp_mqtt5_publish_property_config_t property = {};
            property.content_type = "text/plain";
            REQUIRE(esp_mqtt5_client_set_publish_property(mqtt5_client.get(),
                                                          &property) == ESP_OK);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 1, 0, true) > 0);
            REQUIRE(esp_mqtt_client_get_outbox_size(mqtt5_client.get()) > size_without);
        }
        SECTION("failed enqueue clears staged MQTT 5 publish properties") {
            config.session.protocol_ver = MQTT_PROTOCOL_V_5;
            auto mqtt5_client = unique_mqtt_client{esp_mqtt_client_init(&config)};
            REQUIRE(mqtt5_client != nullptr);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 1, 0, true) > 0);
            int size_without = esp_mqtt_client_get_outbox_size(mqtt5_client.get());
            esp_mqtt5_publish_property_config_t property = {};
            property.content_type = "text/plain";
            REQUIRE(esp_mqtt5_client_set_publish_property(mqtt5_client.get(),
                                                          &property) == ESP_OK);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "", "x",
                                            1, 1, 0, true) == -1);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 1, 0, true) > 0);
            REQUIRE(esp_mqtt_client_get_outbox_size(mqtt5_client.get()) ==
                    2 * size_without);
            esp_mqtt5_publish_property_config_t stale = {};
            stale.content_type = "text/plain";
            REQUIRE(esp_mqtt5_client_set_publish_property(mqtt5_client.get(),
                                                          &stale) == ESP_OK);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 0, 0, false) == -1);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 1, 0, true) > 0);
            REQUIRE(esp_mqtt_client_get_outbox_size(mqtt5_client.get()) ==
                    3 * size_without);
        }
        SECTION("MQTT 5 enqueue takes the property lock then the outbox lock, never the API lock") {
            config.session.protocol_ver = MQTT_PROTOCOL_V_5;
            auto mqtt5_client = unique_mqtt_client{esp_mqtt_client_init(&config)};
            REQUIRE(mqtt5_client != nullptr);
            esp_mqtt5_publish_property_config_t property = {};
            property.content_type = "text/plain";
            lock_trace.taken.clear();
            REQUIRE(esp_mqtt5_client_set_publish_property(mqtt5_client.get(),
                                                          &property) == ESP_OK);
            REQUIRE(lock_trace.taken == std::vector{MQTT5_STATE_LOCK});
            lock_trace.taken.clear();
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 1, 0, true) > 0);
            REQUIRE(lock_trace.taken == std::vector{MQTT5_STATE_LOCK, OUTBOX_LOCK, OUTBOX_LOCK});
            lock_trace.taken.clear();
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "", "x",
                                            1, 1, 0, true) == -1);
            REQUIRE(lock_trace.taken == std::vector{MQTT5_STATE_LOCK});
            REQUIRE(no_lock_held());
        }
        SECTION("MQTT 5 publish follows the api, property, outbox lock order") {
            config.session.protocol_ver = MQTT_PROTOCOL_V_5;
            auto mqtt5_client = unique_mqtt_client{esp_mqtt_client_init(&config)};
            REQUIRE(mqtt5_client != nullptr);
            lock_trace.taken.clear();
            REQUIRE(esp_mqtt_client_publish(mqtt5_client.get(), "t", "x", 0, 1, 0) > 0);
            REQUIRE(lock_trace.taken == std::vector{API_LOCK, MQTT5_STATE_LOCK, OUTBOX_LOCK, OUTBOX_LOCK});
            REQUIRE(no_lock_held());
            lock_trace.taken.clear();
            REQUIRE(esp_mqtt_client_publish(mqtt5_client.get(), "", "x", 1, 1, 0) == -1);
            REQUIRE(lock_trace.taken == std::vector{API_LOCK, MQTT5_STATE_LOCK});
            REQUIRE(no_lock_held());
            const size_t pub_size = mqtt5_msg_publish_required_size("t", 1, 1, nullptr, nullptr);
            config.outbox.limit = pub_size;
            REQUIRE(esp_mqtt_set_config(mqtt5_client.get(), &config) == ESP_OK);
            lock_trace.taken.clear();
            REQUIRE(esp_mqtt_client_publish(mqtt5_client.get(), "t", "x", 1, 1, 0) == -2);
            REQUIRE(lock_trace.taken == std::vector{API_LOCK, MQTT5_STATE_LOCK, OUTBOX_LOCK});
            REQUIRE(no_lock_held());
        }
        SECTION("outbox-full rejection clears staged MQTT 5 publish and subscribe properties") {
            esp_transport_write_Stub(capture_last_packet_write);
            config.session.protocol_ver = MQTT_PROTOCOL_V_5;
            auto mqtt5_client = unique_mqtt_client{esp_mqtt_client_init(&config)};
            REQUIRE(mqtt5_client != nullptr);
            test_mqtt_client_set_connected(
                mqtt5_client.get(), reinterpret_cast<esp_transport_handle_t>(&transport));
            const size_t pub_size = mqtt5_msg_publish_required_size("t", 1, 1, nullptr, nullptr);
            config.outbox.limit = pub_size;
            REQUIRE(esp_mqtt_set_config(mqtt5_client.get(), &config) == ESP_OK);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 1, 0, true) > 0);
            REQUIRE(esp_mqtt_client_get_outbox_size(mqtt5_client.get()) ==
                    static_cast<int>(pub_size));
            esp_mqtt5_publish_property_config_t pub_prop = {};
            pub_prop.content_type = "text/plain";
            REQUIRE(esp_mqtt5_client_set_publish_property(mqtt5_client.get(),
                                                          &pub_prop) == ESP_OK);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 1, 0, true) == -2);
            esp_mqtt5_subscribe_property_config_t sub_prop = {};
            sub_prop.subscribe_id = 7;
            REQUIRE(esp_mqtt5_client_set_subscribe_property(mqtt5_client.get(),
                                                            &sub_prop) == ESP_OK);
            REQUIRE(esp_mqtt_client_subscribe_single(mqtt5_client.get(), "t", 1) == -2);
            config.outbox.limit = 0;
            REQUIRE(esp_mqtt_set_config(mqtt5_client.get(), &config) == ESP_OK);
            REQUIRE(esp_mqtt_client_enqueue(mqtt5_client.get(), "t", "x",
                                            0, 1, 0, true) > 0);
            REQUIRE(esp_mqtt_client_get_outbox_size(mqtt5_client.get()) ==
                    static_cast<int>(2 * pub_size));
            esp_mqtt_topic_t topic = {.filter = "t", .qos = 1};
            const size_t sub_size_plain = mqtt5_msg_subscribe_required_size(&topic, 1, nullptr);
            REQUIRE(esp_mqtt_client_subscribe_single(mqtt5_client.get(), "t", 1) > 0);
            REQUIRE(esp_mqtt_client_get_outbox_size(mqtt5_client.get()) ==
                    static_cast<int>(2 * pub_size + sub_size_plain));
        }
#endif
        SECTION("Client with all allocating configuration set") {
            rc::check("esp_mqtt_client_init succeeds with arbitrary config fields",
            [&] {
                auto char_gen = rc::gen::elementOf(char_set);
                auto host = *rc::gen::container<std::string>(
                    *rc::gen::inRange<int>(1, 20), char_gen).as("host");
                auto path = *rc::gen::container<std::string>(
                    *rc::gen::inRange<int>(1, 10), char_gen).as("path");
                auto username = *rc::gen::container<std::string>(
                    *rc::gen::inRange<int>(1, 10), char_gen).as("username");
                auto client_id = *rc::gen::container<std::string>(
                    *rc::gen::inRange<int>(1, 10), char_gen).as("client_id");
                auto password = *rc::gen::container<std::string>(
                    *rc::gen::inRange<int>(1, 10), char_gen).as("password");
                auto lw_topic = *rc::gen::container<std::string>(
                    *rc::gen::inRange<int>(1, 10), char_gen).as("lw_topic");
                auto lw_msg = *rc::gen::container<std::string>(
                    *rc::gen::inRange<int>(1, 10), char_gen).as("lw_msg");

                esp_mqtt_client_config_t alloc_cfg{};
                alloc_cfg.broker = {
                    .address = {.hostname = host.data(), .path = path.data()}
                };
                alloc_cfg.credentials = {
                    .username = username.data(),
                                        .client_id = client_id.data(),
                    .authentication = {.password = password.data()}
                };
                alloc_cfg.session = {
                    .last_will{.topic = lw_topic.data(), .msg = lw_msg.data()}
                };
                auto client = unique_mqtt_client{esp_mqtt_client_init(&alloc_cfg)};
                const bool client_is_valid = client != nullptr;
                RC_ASSERT(client_is_valid);
            });
        }
    }
}
