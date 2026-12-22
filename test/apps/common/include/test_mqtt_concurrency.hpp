/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <chrono>
#include <concepts>
#include <cstdint>
#include <semaphore>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include "esp_pthread.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "test_mqtt_client_common.hpp"

namespace mqtt_test
{

inline constexpr uint32_t TIMEOUT_MS = 15000;
inline constexpr EventBits_t CONNECT_BIT = BIT0;
inline constexpr EventBits_t SUBSCRIBED_BIT = BIT1;
inline constexpr EventBits_t ALL_DATA_BIT = BIT2;

template <typename Fn>
concept ThreadFn = std::invocable<Fn> || std::invocable<Fn, std::stop_token>;

inline std::jthread spawn_thread(const char *name, uint32_t stack, int prio, ThreadFn auto &&fn)
{
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.thread_name = name;
    cfg.stack_size = stack;
    cfg.prio = prio;
    cfg.pin_to_core = tskNO_AFFINITY;
    REQUIRE(esp_pthread_set_cfg(&cfg) == ESP_OK);
    return std::jthread(std::forward<decltype(fn)>(fn));
}

inline std::string event_payload(const esp_mqtt_event_t *event)
{
    if (event->data == nullptr || event->data_len <= 0) {
        return {};
    }

    return {event->data, static_cast<size_t>(event->data_len)};
}

inline UniqueClient make_connected_client(const esp_mqtt_client_config_t &cfg,
                                          ScopedEventGroup &event,
                                          const char *sub_topic, int qos)
{
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);
    esp_mqtt_client_register_event(client.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
    [](void *arg, esp_event_base_t, int32_t event_id, void *) {
        auto *events = static_cast<ScopedEventGroup *>(arg);

        if (event_id == MQTT_EVENT_CONNECTED) {
            events->set(CONNECT_BIT);
        } else if (event_id == MQTT_EVENT_SUBSCRIBED) {
            events->set(SUBSCRIBED_BIT);
        }
    }, &event);
    REQUIRE(esp_mqtt_client_start(client.get()) == ESP_OK);
    REQUIRE(event.wait(CONNECT_BIT, TIMEOUT_MS));
    REQUIRE(esp_mqtt_client_subscribe(client.get(), sub_topic, qos) != -1);
    REQUIRE(event.wait(SUBSCRIBED_BIT, TIMEOUT_MS, true));
    return client;
}

/**
 * BasicLockable wrapper that holds client->api_lock by parking esp_mqtt_task
 * inside MQTT_USER_EVENT. Compatible with std::scoped_lock, std::lock_guard,
 * and std::unique_lock.
 */
class MqttClientLock
{
public:
    explicit MqttClientLock(esp_mqtt_client_handle_t client,
                            std::chrono::milliseconds timeout = std::chrono::milliseconds(TIMEOUT_MS))
        : client_(client), timeout_(timeout)
    {
        REQUIRE(esp_mqtt_client_register_event(client_, MQTT_USER_EVENT, &on_user_event, this) == ESP_OK);
    }

    ~MqttClientLock()
    {
        esp_mqtt_client_unregister_event(client_, MQTT_USER_EVENT, &on_user_event);
    }

    MqttClientLock(const MqttClientLock &) = delete;
    MqttClientLock &operator=(const MqttClientLock &) = delete;

    void lock()
    {
        esp_mqtt_event_t ev = {};
        ev.event_id = MQTT_USER_EVENT;
        REQUIRE(esp_mqtt_dispatch_custom_event(client_, &ev) == ESP_OK);

        if (!task_locked_.try_acquire_for(timeout_)) {
            resume_task_.release();
            FAIL("Timed out waiting for mqtt_task to park in MQTT_USER_EVENT");
        }
    }

    void unlock()
    {
        resume_task_.release();
    }

private:
    static void on_user_event(void *arg, esp_event_base_t, int32_t, void *)
    {
        auto *self = static_cast<MqttClientLock *>(arg);
        self->task_locked_.release();
        self->resume_task_.acquire();
    }

    esp_mqtt_client_handle_t client_;
    std::chrono::milliseconds timeout_;
    std::binary_semaphore task_locked_{0};
    std::binary_semaphore resume_task_{0};
};

} // namespace mqtt_test
