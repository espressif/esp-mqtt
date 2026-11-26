/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <catch2/catch_test_macros.hpp>
#include "mqtt_client.h"
#include "mqtt5_client.h"
#include "test_mqtt_client_common.hpp"

using mqtt_test::BrokerCapture;
using mqtt_test::LocalBroker;
using mqtt_test::unique_topic;
using mqtt_test::UniqueClient;

namespace
{

const esp_mqtt5_user_property_item_t USER_PROPS[3] = {
    { "board", "esp32" },
    { "u", "user" },
    { "p", "password" },
};

} // namespace

TEST_CASE("mqtt5 connect and disconnect", "[mqtt5][broker]")
{
    LocalBroker broker;
    BrokerCapture cap;
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.network.disable_auto_reconnect = true;
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
    esp_mqtt5_connection_property_config_t connect_property = {};
    connect_property.session_expiry_interval = 10;
    connect_property.maximum_packet_size = 1024;
    connect_property.receive_maximum = 65535;
    connect_property.topic_alias_maximum = 2;
    connect_property.request_resp_info = true;
    connect_property.request_problem_info = true;
    esp_mqtt5_disconnect_property_config_t disconnect_property = {};
    disconnect_property.session_expiry_interval = 10;
    disconnect_property.disconnect_reason = 0;
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);
    esp_mqtt_client_register_event(client.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
    REQUIRE(esp_mqtt5_client_set_user_property(&connect_property.user_property,
                                               const_cast<esp_mqtt5_user_property_item_t *>(USER_PROPS), 3) == ESP_OK);
    REQUIRE(esp_mqtt5_client_set_connect_property(client.get(), &connect_property) == ESP_OK);
    esp_mqtt5_client_delete_user_property(connect_property.user_property);
    REQUIRE(esp_mqtt_client_start(client.get()) == ESP_OK);
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    REQUIRE(esp_mqtt5_client_set_user_property(&disconnect_property.user_property,
                                               const_cast<esp_mqtt5_user_property_item_t *>(USER_PROPS), 3) == ESP_OK);
    REQUIRE(esp_mqtt5_client_set_disconnect_property(client.get(), &disconnect_property) == ESP_OK);
    esp_mqtt5_client_delete_user_property(disconnect_property.user_property);
    esp_mqtt_client_disconnect(client.get());
    REQUIRE(cap.events.wait(BrokerCapture::DISCONNECT_BIT, 10000, true));
    esp_mqtt_client_reconnect(client.get());
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
}

TEST_CASE("mqtt5 subscribe and publish", "[mqtt5][broker]")
{
    LocalBroker broker;
    BrokerCapture cap;
    auto topic = unique_topic("topic");
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
    esp_mqtt5_publish_property_config_t publish_property = {};
    publish_property.payload_format_indicator = 1;
    publish_property.message_expiry_interval = 1000;
    publish_property.topic_alias = 1;
    publish_property.response_topic = "topic/test/response";
    publish_property.correlation_data = "123456";
    publish_property.correlation_data_len = 6;
    publish_property.content_type = "json";
    esp_mqtt5_subscribe_property_config_t subscribe_property = {};
    subscribe_property.subscribe_id = 25555;
    subscribe_property.no_local_flag = false;
    subscribe_property.retain_as_published_flag = true;
    subscribe_property.retain_handle = 0;
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);
    esp_mqtt_client_register_event(client.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
    REQUIRE(esp_mqtt_client_start(client.get()) == ESP_OK);
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    REQUIRE(esp_mqtt5_client_set_subscribe_property(client.get(), &subscribe_property) == ESP_OK);
    REQUIRE(esp_mqtt_client_subscribe(client.get(), topic.c_str(), 2) != -1);
    REQUIRE(esp_mqtt5_client_set_publish_property(client.get(), &publish_property) == ESP_OK);
    REQUIRE(esp_mqtt_client_publish(client.get(), topic.c_str(), "message", 0, 2, 0) != -1);
    REQUIRE(cap.events.wait(BrokerCapture::DATA_BIT, 10000, true));
    CHECK(cap.qos() == 2);
    REQUIRE(esp_mqtt_client_publish(client.get(), topic.c_str(), "message", 0, 1, 0) != -1);
    REQUIRE(cap.events.wait(BrokerCapture::DATA_BIT, 10000, true));
    CHECK(cap.qos() == 1);
}

TEST_CASE("mqtt5 lwt clean disconnect", "[mqtt5][broker]")
{
    LocalBroker broker;
    BrokerCapture cap;
    auto lwt = unique_topic("lwt");
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.credentials.set_null_client_id = true;
    cfg.session.last_will.topic = lwt.c_str();
    cfg.session.last_will.msg = "lwt_msg";
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
    esp_mqtt5_connection_property_config_t connect_property = {};
    connect_property.will_delay_interval = 10;
    connect_property.payload_format_indicator = true;
    connect_property.message_expiry_interval = 10;
    connect_property.content_type = "json";
    connect_property.response_topic = "test/response";
    connect_property.correlation_data = "123456";
    connect_property.correlation_data_len = 6;
    UniqueClient client1{esp_mqtt_client_init(&cfg)};
    UniqueClient client2{esp_mqtt_client_init(&cfg)};
    REQUIRE(client1);
    REQUIRE(client2);
    esp_mqtt_client_register_event(client1.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
    esp_mqtt_client_register_event(client2.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
    REQUIRE(esp_mqtt5_client_set_connect_property(client1.get(), &connect_property) == ESP_OK);
    REQUIRE(esp_mqtt5_client_set_connect_property(client2.get(), &connect_property) == ESP_OK);
    REQUIRE(esp_mqtt_client_start(client1.get()) == ESP_OK);
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    REQUIRE(esp_mqtt_client_start(client2.get()) == ESP_OK);
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    REQUIRE(esp_mqtt_client_subscribe(client1.get(), lwt.c_str(), 0) != -1);
    REQUIRE(esp_mqtt_client_subscribe(client2.get(), lwt.c_str(), 0) != -1);
    esp_mqtt_client_disconnect(client1.get());
    REQUIRE(cap.events.wait(BrokerCapture::DISCONNECT_BIT, 10000, true));
    esp_mqtt_client_reconnect(client1.get());
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    REQUIRE(esp_mqtt_client_subscribe(client1.get(), lwt.c_str(), 0) != -1);
    esp_mqtt_client_stop(client2.get());
    REQUIRE(esp_mqtt_client_start(client2.get()) == ESP_OK);
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    REQUIRE(esp_mqtt_client_subscribe(client2.get(), lwt.c_str(), 0) != -1);
    REQUIRE(esp_mqtt_client_publish(client1.get(), lwt.c_str(), "no-lwt", 0, 0, 0) != -1);
    REQUIRE(cap.events.wait(BrokerCapture::DATA_BIT, 10000, true));
    CHECK(cap.lwt_count() == 0);
}

TEST_CASE("mqtt5 subscribe payload", "[mqtt5][broker]")
{
    LocalBroker broker;
    BrokerCapture cap;
    auto topic = unique_topic("topic");
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.network.disable_auto_reconnect = true;
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);
    esp_mqtt_client_register_event(client.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
    REQUIRE(esp_mqtt_client_start(client.get()) == ESP_OK);
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    REQUIRE(esp_mqtt_client_subscribe(client.get(), topic.c_str(), 2) != -1);
    REQUIRE(cap.events.wait(BrokerCapture::SUBSCRIBE_BIT, 10000, true));
    CHECK(cap.granted_qos() == 2);
    REQUIRE(esp_mqtt_client_subscribe(client.get(), topic.c_str(), 0) != -1);
    REQUIRE(cap.events.wait(BrokerCapture::SUBSCRIBE_BIT, 10000, true));
    CHECK(cap.granted_qos() == 0);
}

TEST_CASE("mqtt5 server properties", "[mqtt5][broker]")
{
    LocalBroker broker;
    BrokerCapture cap;
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.network.disable_auto_reconnect = true;
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);
    esp_mqtt_client_register_event(client.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
    REQUIRE(esp_mqtt_client_start(client.get()) == ESP_OK);
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    REQUIRE(cap.received());
    CHECK(cap.server().max_qos <= 2);
    CHECK(cap.server().receive_maximum > 0);
}
