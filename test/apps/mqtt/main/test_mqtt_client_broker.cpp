/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <catch2/catch_test_macros.hpp>
#include "mqtt_client.h"
#include "test_mqtt_client_common.hpp"

using mqtt_test::BrokerCapture;
using mqtt_test::LocalBroker;
using mqtt_test::unique_topic;
using mqtt_test::UniqueClient;

TEST_CASE("mqtt connect and disconnect", "[mqtt][broker]")
{
    LocalBroker broker;
    BrokerCapture cap;
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.network.disable_auto_reconnect = true;
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);
    esp_mqtt_client_register_event(client.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
    REQUIRE(esp_mqtt_client_start(client.get()) == ESP_OK);
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    esp_mqtt_client_disconnect(client.get());
    REQUIRE(cap.events.wait(BrokerCapture::DISCONNECT_BIT, 10000, true));
    esp_mqtt_client_reconnect(client.get());
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
}

TEST_CASE("mqtt subscribe and publish", "[mqtt][broker]")
{
    LocalBroker broker;
    BrokerCapture cap;
    auto topic = unique_topic("topic");
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    UniqueClient client{esp_mqtt_client_init(&cfg)};
    REQUIRE(client);
    esp_mqtt_client_register_event(client.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
    REQUIRE(esp_mqtt_client_start(client.get()) == ESP_OK);
    REQUIRE(cap.events.wait(BrokerCapture::CONNECT_BIT, 10000, true));
    REQUIRE(esp_mqtt_client_subscribe(client.get(), topic.c_str(), 2) != -1);
    REQUIRE(esp_mqtt_client_publish(client.get(), topic.c_str(), "message", 0, 2, 0) != -1);
    REQUIRE(cap.events.wait(BrokerCapture::DATA_BIT, 10000, true));
    CHECK(cap.qos() == 2);
    REQUIRE(esp_mqtt_client_publish(client.get(), topic.c_str(), "message", 0, 1, 0) != -1);
    REQUIRE(cap.events.wait(BrokerCapture::DATA_BIT, 10000, true));
    CHECK(cap.qos() == 1);
}

TEST_CASE("mqtt lwt clean disconnect", "[mqtt][broker]")
{
    LocalBroker broker;
    BrokerCapture cap;
    auto lwt = unique_topic("lwt");
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.credentials.set_null_client_id = true;
    cfg.session.last_will.topic = lwt.c_str();
    cfg.session.last_will.msg = "lwt_msg";
    UniqueClient client1{esp_mqtt_client_init(&cfg)};
    UniqueClient client2{esp_mqtt_client_init(&cfg)};
    REQUIRE(client1);
    REQUIRE(client2);
    esp_mqtt_client_register_event(client1.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
    esp_mqtt_client_register_event(client2.get(), static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
                                   BrokerCapture::on_event, &cap);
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

TEST_CASE("mqtt subscribe payload", "[mqtt][broker]")
{
    LocalBroker broker;
    BrokerCapture cap;
    auto topic = unique_topic("topic");
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = broker.uri();
    cfg.network.disable_auto_reconnect = true;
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
