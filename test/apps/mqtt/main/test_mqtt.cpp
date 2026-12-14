/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <catch2/catch_test_macros.hpp>
#include "mqtt_client.h"
#include "test_mqtt_client_common.hpp"

using mqtt_test::make_payload;
using mqtt_test::UniqueClient;

TEST_CASE("mqtt init with invalid url", "[mqtt][lifecycle]")
{
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = "INVALID";
    CHECK(esp_mqtt_client_init(&cfg) == nullptr);
}

TEST_CASE("mqtt init and deinit", "[mqtt][lifecycle]")
{
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = "mqtts://localhost:8883";
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);
}

TEST_CASE("mqtt enqueue and destroy outbox", "[mqtt][outbox]")
{
    constexpr int MESSAGES = 20;
    static constexpr auto PAYLOAD = make_payload<2000>();
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = "mqtts://localhost:8883";
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);

    for (int i = 0; i < MESSAGES; ++i) {
        REQUIRE(esp_mqtt_client_publish(client.get(), "test", PAYLOAD.data(), PAYLOAD.size(), 1, 0) != -1);
    }

    CHECK(esp_mqtt_client_get_outbox_size(client.get()) >= MESSAGES * static_cast<int>(PAYLOAD.size()));
}
