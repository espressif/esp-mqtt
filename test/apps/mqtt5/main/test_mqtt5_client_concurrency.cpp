/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <semaphore>
#include <set>
#include <string>
#include <thread>
#include <catch2/catch_test_macros.hpp>
#include "mqtt_client.h"
#include "test_mqtt_concurrency.hpp"
#include "test_mqtt_enqueue_publish.hpp"

using namespace mqtt_test;

namespace
{

std::string owner_property_value(const esp_mqtt_event_t *event)
{
    if (event->property == nullptr || event->property->user_property == nullptr) {
        return {};
    }

    uint8_t count = esp_mqtt5_client_get_user_property_count(event->property->user_property);

    if (count == 0) {
        return {};
    }

    std::vector<esp_mqtt5_user_property_item_t> items(count);

    if (esp_mqtt5_client_get_user_property(event->property->user_property, items.data(), &count) != ESP_OK) {
        return {};
    }

    std::string value;

    for (uint8_t i = 0; i < count; ++i) {
        if (value.empty() && items[i].key != nullptr && std::strcmp(items[i].key, "owner") == 0 &&
                items[i].value != nullptr) {
            value = items[i].value;
        }

        free(const_cast<char *>(items[i].key));
        free(const_cast<char *>(items[i].value));
    }

    return value;
}

class StagedUserProperty
{
public:
    ~StagedUserProperty()
    {
        esp_mqtt5_client_delete_user_property(handle_);
    }

    esp_err_t stage(esp_mqtt_client_handle_t client, const char *value)
    {
        esp_mqtt5_user_property_item_t item[] = {{"owner", value}};

        if (esp_mqtt5_client_set_user_property(&handle_, item, 1) != ESP_OK) {
            return ESP_FAIL;
        }

        config_.user_property = handle_;
        return esp_mqtt5_client_set_publish_property(client, &config_);
    }

private:
    mqtt5_user_property_handle_t handle_{nullptr};
    esp_mqtt5_publish_property_config_t config_{};
};

} // namespace

TEST_CASE("mqtt5 concurrent enqueue and publish hardware smoke", "[mqtt5][concurrency]")
{
    mqtt_test::run_concurrent_enqueue_publish(MQTT_PROTOCOL_V_5);
}

TEST_CASE("mqtt5 publish user property stays with the task that staged it", "[mqtt5][concurrency]")
{
    LocalBroker broker;
    const std::string topic = unique_topic("m5prop");
    constexpr const char *kOwnedPayload = "owned:task-a";
    constexpr const char *kPlainPayload = "plain:task-b";
    constexpr int kExpectedTotal = 2;
    struct TestContext {
        ScopedEventGroup events;
        std::set<std::string> received;
        int mismatches{0};
    } context;
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
    cfg.network.disable_auto_reconnect = true;
    UniqueClient client = make_connected_client(cfg, context.events, topic.c_str(), 1);
    esp_mqtt_client_register_event(client.get(), MQTT_EVENT_DATA,
    [](void *arg, esp_event_base_t, int32_t, void *event_data) {
        auto *context = static_cast<TestContext *>(arg);
        const auto *data = static_cast<const esp_mqtt_event_t *>(event_data);
        const std::string payload = event_payload(data);
        const std::string owner = owner_property_value(data);
        const bool owned = payload.starts_with("owned:");
        const bool plain = payload.starts_with("plain:");

        if (owned) {
            if (owner != payload.substr(std::strlen("owned:"))) {
                context->mismatches++;
            }
        } else if (!plain || !owner.empty()) {
            context->mismatches++;
        }

        context->received.emplace(payload);

        if (static_cast<int>(context->received.size()) >= kExpectedTotal) {
            context->events.set(ALL_DATA_BIT);
        }
    }, &context);
    std::atomic<esp_err_t> owner_rc{ESP_FAIL};
    std::atomic<esp_err_t> other_rc{ESP_FAIL};
    std::atomic<int> owner_id{-1};
    std::atomic<int> other_id{-1};
    std::binary_semaphore owner_staged{0};
    std::binary_semaphore owner_release{0};
    std::binary_semaphore owner_done{0};
    std::binary_semaphore other_done{0};
    std::jthread owner_thread;
    {
        struct ReleaseOwner {
            std::binary_semaphore &sem;
            ~ReleaseOwner()
            {
                sem.release();
            }
        } release_owner{owner_release};
        owner_thread = spawn_thread("prop_own", 6144, 5, [&] {
            StagedUserProperty staged;
            const esp_err_t rc = staged.stage(client.get(), "task-a");
            owner_rc.store(rc);
            owner_staged.release();
            owner_release.acquire();

            if (rc == ESP_OK) {
                owner_id.store(esp_mqtt_client_enqueue(client.get(), topic.c_str(), kOwnedPayload,
                                                       static_cast<int>(std::strlen(kOwnedPayload)), 1, 0, true));
            }

            owner_done.release();
        });
        REQUIRE(owner_staged.try_acquire_for(std::chrono::milliseconds(TIMEOUT_MS)));
        std::jthread other_thread = spawn_thread("prop_oth", 6144, 5, [&] {
            StagedUserProperty staged;
            other_rc.store(staged.stage(client.get(), "task-b"));
            other_id.store(esp_mqtt_client_enqueue(client.get(), topic.c_str(), kPlainPayload,
                                                   static_cast<int>(std::strlen(kPlainPayload)), 1, 0, true));
            other_done.release();
        });
        REQUIRE(other_done.try_acquire_for(std::chrono::milliseconds(TIMEOUT_MS)));
    }
    REQUIRE(owner_done.try_acquire_for(std::chrono::milliseconds(TIMEOUT_MS)));
    CHECK(owner_rc.load() == ESP_OK);
    CHECK(other_rc.load() == ESP_ERR_INVALID_STATE);
    CHECK(owner_id.load() > 0);
    CHECK(other_id.load() > 0);
    REQUIRE(context.events.wait(ALL_DATA_BIT, TIMEOUT_MS));
    CHECK(context.mismatches == 0);
    CHECK(context.received.size() == kExpectedTotal);
    REQUIRE(esp_mqtt_client_stop(client.get()) == ESP_OK);
}
