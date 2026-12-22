/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "test_mqtt_enqueue_publish.hpp"

#include <atomic>
#include <chrono>
#include <latch>
#include <mutex>
#include <ranges>
#include <semaphore>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "test_mqtt_concurrency.hpp"

namespace mqtt_test
{

void run_concurrent_enqueue_publish(esp_mqtt_protocol_ver_t protocol)
{
    LocalBroker broker;
    constexpr const char *topic = "conc";
    constexpr int kProducers = 3;
    constexpr int kMsgsPerProducer = 6;
    struct TestContext {
        ScopedEventGroup events;
        std::set<std::string> received;
    } context;
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.session.protocol_ver = protocol;
    cfg.network.disable_auto_reconnect = true;
    UniqueClient client = make_connected_client(cfg, context.events, topic, 2);
    SECTION("enqueue bypasses api_lock while publish blocks") {
        std::atomic<int> pub_id{-1};
        std::atomic<int> enq_id{-1};
        std::binary_semaphore pub_started{0};
        std::binary_semaphore pub_done{0};
        std::binary_semaphore enq_done{0};
        MqttClientLock client_lock{client.get()};
        std::jthread pub_thread;
        std::jthread enq_thread;
        {
            std::scoped_lock lk{client_lock};
            pub_thread = spawn_thread("pub_blk", 4096, 5, [&] {
                pub_started.release();
                pub_id.store(esp_mqtt_client_publish(client.get(), topic, "ctrl", 4, 1, 0));
                pub_done.release();
            });
            REQUIRE(pub_started.try_acquire_for(std::chrono::milliseconds(TIMEOUT_MS)));
            enq_thread = spawn_thread("enq_nb", 4096, 5, [&] {
                enq_id.store(esp_mqtt_client_enqueue(client.get(), topic, "nb", 2, 1, 0, true));
                enq_done.release();
            });
            REQUIRE(enq_done.try_acquire_for(std::chrono::milliseconds(TIMEOUT_MS)));
            CHECK(enq_id.load() > 0);
            CHECK(esp_mqtt_client_get_outbox_size(client.get()) > 0);
            REQUIRE_FALSE(pub_done.try_acquire());
        }
        REQUIRE(pub_done.try_acquire_for(std::chrono::milliseconds(TIMEOUT_MS)));
        CHECK(pub_id.load() > 0);
    }
    SECTION("concurrent enqueue and publish") {
        constexpr int kExpectedTotal = kProducers * kMsgsPerProducer;
        esp_mqtt_client_register_event(client.get(), MQTT_EVENT_DATA,
        [](void *arg, esp_event_base_t, int32_t, void *event_data) {
            auto *context = static_cast<TestContext *>(arg);
            const auto *data = static_cast<const esp_mqtt_event_t *>(event_data);
            context->received.emplace(event_payload(data));

            if (static_cast<int>(context->received.size()) >= kExpectedTotal) {
                context->events.set(ALL_DATA_BIT);
            }
        }, &context);
        std::atomic<int> errors{0};
        std::latch start_gate{kProducers + 1};
        auto send_message = [&](int producer_id, int seq) {
            const int qos = (producer_id + seq) % 3;
            const std::string payload = std::to_string(producer_id) + ":" + std::to_string(seq);
            const auto len = static_cast<int>(payload.size());
            const bool use_enqueue = ((producer_id + seq) % 2) != 0;
            const int msg_id = use_enqueue
                               ? esp_mqtt_client_enqueue(client.get(), topic, payload.data(), len, qos, 0, true)
                               : esp_mqtt_client_publish(client.get(), topic, payload.data(), len, qos, 0);

            if (msg_id < 0 || (qos > 0 && msg_id == 0)) {
                errors.fetch_add(1);
            }
        };
        {
            std::jthread poller = spawn_thread("poller", 4096, 3, [&](std::stop_token stop) {
                start_gate.arrive_and_wait();

                while (!stop.stop_requested()) {
                    if (esp_mqtt_client_get_outbox_size(client.get()) < 0) {
                        errors.fetch_add(1);
                    }

                    std::this_thread::yield();
                }
            });
            auto producers = std::views::iota(0, kProducers)
            | std::views::transform([&](int producer_id) {
                return spawn_thread("prod", 4096, 4 + (producer_id % 2), [ &, producer_id] {
                    start_gate.arrive_and_wait();

                    for (int seq : std::views::iota(0, kMsgsPerProducer)) {
                        send_message(producer_id, seq);
                    }
                });
            })
            | std::ranges::to<std::vector>();
        }
        CHECK(errors.load() == 0);
        REQUIRE(context.events.wait(ALL_DATA_BIT, TIMEOUT_MS));
    }
    REQUIRE(esp_mqtt_client_stop(client.get()) == ESP_OK);
}

} // namespace mqtt_test
