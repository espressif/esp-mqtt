/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <catch2/catch_test_macros.hpp>
#include "mqtt_client.h"
#include "mqtt5_client.h"
#include "test_mqtt_client_common.hpp"

using mqtt_test::make_payload;
using mqtt_test::UniqueClient;

namespace
{

const esp_mqtt5_user_property_item_t USER_PROPS[3] = {
    { "board", "esp32" },
    { "u", "user" },
    { "p", "password" },
};

} // namespace

TEST_CASE("mqtt5 init with invalid url", "[mqtt5][lifecycle]")
{
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = "INVALID";
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
    CHECK(esp_mqtt_client_init(&cfg) == nullptr);
}

TEST_CASE("mqtt5 init and deinit", "[mqtt5][lifecycle]")
{
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = "mqtts://localhost:8883";
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
    cfg.credentials.username = "123";
    cfg.credentials.authentication.password = "456";
    cfg.session.last_will.topic = "topic/will";
    cfg.session.last_will.msg = "i will leave";
    cfg.session.last_will.msg_len = 12;
    cfg.session.last_will.qos = 1;
    cfg.session.last_will.retain = true;
    esp_mqtt5_connection_property_config_t connect_property = {};
    connect_property.session_expiry_interval = 10;
    connect_property.maximum_packet_size = 1024;
    connect_property.receive_maximum = 65535;
    connect_property.topic_alias_maximum = 2;
    connect_property.request_resp_info = true;
    connect_property.request_problem_info = true;
    connect_property.will_delay_interval = 10;
    connect_property.payload_format_indicator = true;
    connect_property.message_expiry_interval = 10;
    connect_property.content_type = "json";
    connect_property.response_topic = "test/response";
    connect_property.correlation_data = "123456";
    connect_property.correlation_data_len = 6;
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);
    REQUIRE(esp_mqtt5_client_set_user_property(&connect_property.user_property,
                                               const_cast<esp_mqtt5_user_property_item_t *>(USER_PROPS), 3) == ESP_OK);
    REQUIRE(esp_mqtt5_client_set_user_property(&connect_property.will_user_property,
                                               const_cast<esp_mqtt5_user_property_item_t *>(USER_PROPS), 3) == ESP_OK);
    REQUIRE(esp_mqtt5_client_set_connect_property(client.get(), &connect_property) == ESP_OK);
    esp_mqtt5_client_delete_user_property(connect_property.user_property);
    esp_mqtt5_client_delete_user_property(connect_property.will_user_property);
}

TEST_CASE("mqtt5 enqueue and destroy outbox", "[mqtt5][outbox]")
{
    constexpr int MESSAGES = 20;
    static constexpr auto PAYLOAD = make_payload<2000>();
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = "mqtts://localhost:8883";
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
    esp_mqtt5_publish_property_config_t publish_property = {};
    publish_property.payload_format_indicator = 1;
    publish_property.message_expiry_interval = 1000;
    publish_property.topic_alias = 0;
    publish_property.response_topic = "topic/test/response";
    publish_property.correlation_data = "123456";
    publish_property.correlation_data_len = 6;
    publish_property.content_type = "json";
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);

    for (int i = 0; i < MESSAGES; ++i) {
        REQUIRE(esp_mqtt5_client_set_user_property(&publish_property.user_property,
                                                   const_cast<esp_mqtt5_user_property_item_t *>(USER_PROPS), 3) == ESP_OK);
        REQUIRE(esp_mqtt5_client_set_publish_property(client.get(), &publish_property) == ESP_OK);
        REQUIRE(esp_mqtt_client_publish(client.get(), "test", PAYLOAD.data(), PAYLOAD.size(), 1, 0) != -1);
        esp_mqtt5_client_delete_user_property(publish_property.user_property);
        publish_property.user_property = nullptr;
    }

    CHECK(esp_mqtt_client_get_outbox_size(client.get()) >= MESSAGES * static_cast<int>(PAYLOAD.size()));
}
