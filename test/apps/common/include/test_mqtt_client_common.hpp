/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <catch2/catch_test_macros.hpp>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_mac.h"
#include "mqtt_client.h"
#ifdef CONFIG_MQTT_PROTOCOL_5
#include "mqtt5_client.h"
#endif
#include "test_mqtt_local_broker.hpp"

namespace mqtt_test
{

struct ClientDeleter {
    void operator()(esp_mqtt_client_handle_t client) const
    {
        esp_mqtt_client_destroy(client);
    }
};

using UniqueClient = std::unique_ptr<std::remove_pointer_t<esp_mqtt_client_handle_t>, ClientDeleter>;

class ScopedEventGroup
{
public:
    ScopedEventGroup() : handle(xEventGroupCreate())
    {
        REQUIRE(handle != nullptr);
    }

    EventGroupHandle_t get() const
    {
        return handle.get();
    }

    void set(EventBits_t mask) const
    {
        xEventGroupSetBits(handle.get(), mask);
    }

    EventBits_t bits() const
    {
        return xEventGroupGetBits(handle.get());
    }

    bool wait(EventBits_t mask, uint32_t timeout_ms = 10000, bool clear_on_exit = false) const
    {
        EventBits_t got = xEventGroupWaitBits(handle.get(), mask, clear_on_exit ? pdTRUE : pdFALSE,
                                              pdTRUE, pdMS_TO_TICKS(timeout_ms));
        return (got & mask) == mask;
    }

private:
    struct Deleter {
        void operator()(EventGroupHandle_t group) const
        {
            vEventGroupDelete(group);
        }
    };

    std::unique_ptr<std::remove_pointer_t<EventGroupHandle_t>, Deleter> handle;
};

class BrokerCapture
{
public:
    static constexpr uint32_t CONNECT_BIT = 1u << 0;
    static constexpr uint32_t DISCONNECT_BIT = 1u << 1;
    static constexpr uint32_t DATA_BIT = 1u << 2;
    static constexpr uint32_t SUBSCRIBE_BIT = 1u << 3;

    static void on_event(void *handler_args, esp_event_base_t, int32_t event_id, void *event_data)
    {
        auto *cap = static_cast<BrokerCapture *>(handler_args);
        const auto *event = static_cast<const esp_mqtt_event_t *>(event_data);
        std::scoped_lock lock(cap->mutex);

        switch (static_cast<esp_mqtt_event_id_t>(event_id)) {
        case MQTT_EVENT_CONNECTED:
#ifdef CONFIG_MQTT_PROTOCOL_5
            if (event->property != nullptr) {
                cap->server_props = event->property->server;
                cap->server_seen = true;
            }

#endif
            cap->events.set(CONNECT_BIT);
            break;

        case MQTT_EVENT_DISCONNECTED:
            cap->events.set(DISCONNECT_BIT);
            break;

        case MQTT_EVENT_DATA: {
            cap->published_qos = event->qos;
            const bool lwt_probe = event->data != nullptr && event->data_len > 0 &&
                                   std::string_view(event->data, static_cast<size_t>(event->data_len)) == "no-lwt";

            if (!lwt_probe) {
                cap->lwt_messages++;
            }

            cap->events.set(DATA_BIT);
            break;
        }

        case MQTT_EVENT_SUBSCRIBED:
            if (event->data != nullptr && event->data_len == 1) {
                cap->granted = static_cast<uint8_t>(event->data[0]);
            }

            cap->events.set(SUBSCRIBE_BIT);
            break;

        default:
            break;
        }
    }

    int qos() const
    {
        std::scoped_lock lock(mutex);
        return published_qos;
    }

    int granted_qos() const
    {
        std::scoped_lock lock(mutex);
        return granted;
    }

    int lwt_count() const
    {
        std::scoped_lock lock(mutex);
        return lwt_messages;
    }

#ifdef CONFIG_MQTT_PROTOCOL_5
    bool received() const
    {
        std::scoped_lock lock(mutex);
        return server_seen;
    }

    esp_mqtt5_server_resp_property_t server() const
    {
        std::scoped_lock lock(mutex);
        return server_props;
    }
#endif

    ScopedEventGroup events;

private:
    mutable std::mutex mutex{};
    int published_qos{-1};
    int granted{-1};
    int lwt_messages{0};
#ifdef CONFIG_MQTT_PROTOCOL_5
    bool server_seen {false};
    esp_mqtt5_server_resp_property_t server_props{};
#endif
};

template <size_t N>
consteval std::array<char, N> make_payload(uint64_t seed = 0x9e3779b97f4a7c15ULL)
{
    std::array<char, N> buf{};
    uint64_t state = seed ? seed : 0x9e3779b97f4a7c15ULL;
    auto xorshift64_byte = [&state]() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<char>(state & 0xffu);
    };
    std::ranges::generate(buf, xorshift64_byte);
    return buf;
}

inline std::string unique_topic(const char *prefix)
{
    std::array<uint8_t, 6> mac{};
    esp_read_mac(mac.data(), ESP_MAC_WIFI_STA);
    std::array<char, 64> buf{};
    std::snprintf(buf.data(), buf.size(), "%s_%02x%02X%02X", prefix, mac[3], mac[4], mac[5]);
    return std::string(buf.data());
}

} // namespace mqtt_test
