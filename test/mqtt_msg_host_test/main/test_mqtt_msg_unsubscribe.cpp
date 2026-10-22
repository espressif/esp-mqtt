/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "test_mqtt_msg_utils.hpp"
#include <catch2/catch_test_macros.hpp>
#include <rapidcheck.h>
#include <rapidcheck/catch.h>
#include <cstdint>
#include <string>

extern "C" {
#include "mqtt5_msg.h"
#include "mqtt_msg.h"
}

using namespace mqtt_msg_test;

TEST_CASE("mqtt3 unsubscribe preserves its packet type and packet id")
{
    const auto topic = std::string{"sensor/one"};
    const auto buffer_size = mqtt_fixed_header_size + 2 + 2 + topic.size();
    auto message = unique_msg(mqtt_msg_create(buffer_size));
    REQUIRE(message != nullptr);
    constexpr auto message_id = uint16_t{42};
    auto *encoded = mqtt_msg_unsubscribe(message.get(), topic.c_str(), message_id);
    REQUIRE(encoded->length > 0);
    REQUIRE(mqtt_get_type(encoded->data) == MQTT_MSG_TYPE_UNSUBSCRIBE);
    REQUIRE(mqtt_get_id(encoded->data, encoded->length) == message_id);
    REQUIRE(mqtt_has_valid_msg_hdr(encoded->data, encoded->length) == 1);
    REQUIRE(mqtt_msg_unsubscribe(message.get(), topic.c_str(), 0)->length == 0);
    auto short_message = unique_msg(mqtt_msg_create(buffer_size - 1));
    REQUIRE(short_message != nullptr);
    REQUIRE(mqtt_msg_unsubscribe(
                short_message.get(), topic.c_str(), message_id)->length == 0);
}

TEST_CASE("mqtt5 unsubscribe preserves its packet type and packet id")
{
    const auto topic = std::string{"sensor/one"};
    const auto buffer_size = mqtt_fixed_header_size + 2 + 2 + topic.size() + 1;
    auto message = unique_msg(mqtt_msg_create(buffer_size));
    REQUIRE(message != nullptr);
    constexpr auto message_id = uint16_t{42};
    auto *encoded = mqtt5_msg_unsubscribe(message.get(), topic.c_str(), message_id, nullptr);
    REQUIRE(encoded->length > 0);
    REQUIRE(mqtt_get_type(encoded->data) == MQTT_MSG_TYPE_UNSUBSCRIBE);
    REQUIRE(mqtt5_get_id(encoded->data, encoded->length) == message_id);
    REQUIRE(mqtt_has_valid_msg_hdr(encoded->data, encoded->length) == 1);
    REQUIRE(mqtt5_msg_unsubscribe(message.get(), topic.c_str(), 0, nullptr)->length == 0);
    auto short_message = unique_msg(mqtt_msg_create(buffer_size - 1));
    REQUIRE(short_message != nullptr);
    REQUIRE(mqtt5_msg_unsubscribe(
                short_message.get(), topic.c_str(), message_id, nullptr)->length == 0);
}

TEST_CASE("mqtt5_msg_unsubscribe encodes shared subscription topic without truncation")
{
    auto property = esp_mqtt5_unsubscribe_property_config_t{};
    property.is_share_subscribe = true;
    property.share_name = "group";
    auto message = unique_msg(mqtt_msg_create(64));
    REQUIRE(message != nullptr);
    auto *encoded = mqtt5_msg_unsubscribe(message.get(), "a/b", 1, &property);
    REQUIRE(encoded->length > 0);
    const auto expected = std::string_view{"\x00\x10$share/group/a/b", 18};
    REQUIRE(as_string_view(encoded->data, encoded->length).find(expected) != std::string_view::npos);
    property.share_name = nullptr;
    REQUIRE(mqtt5_msg_unsubscribe(message.get(), "a/b", 1, &property)->length == 0);
}

TEST_CASE("mqtt_msg_unsubscribe_required_size and mqtt5_msg_unsubscribe_required_size fit the encoded packet")
{
    static constexpr size_t max_slack = 3;
    rc::prop("unsubscribe fits its required size", []() {
        const std::string filter = generate_bytes(*rc::gen::inRange(1, 200), 1, 127);
        const size_t unsubscribe_required_size = mqtt_msg_unsubscribe_required_size(filter.c_str());
        auto unsubscribe = unique_msg(mqtt_msg_create(unsubscribe_required_size));
        RC_ASSERT(unsubscribe != nullptr);
        mqtt_msg_unsubscribe(unsubscribe.get(), filter.c_str(), 1);
        RC_ASSERT(unsubscribe->length > 0);
        RC_ASSERT(unsubscribe_required_size - unsubscribe->length <= max_slack);
    });
    REQUIRE(mqtt_msg_unsubscribe_required_size(nullptr) == 0);
    REQUIRE(mqtt_msg_unsubscribe_required_size("") == 0);
    constexpr size_t mqtt5_max_slack = 6;
    const std::string long_value(200, 'v');
    user_properties user_property;
    REQUIRE(mqtt5_msg_set_user_property(user_property.out(), "key", 3, long_value.c_str(), long_value.size()) == ESP_OK);
    REQUIRE(mqtt5_msg_set_user_property(user_property.out(), "k2", 2, "v2", 2) == ESP_OK);
    esp_mqtt5_unsubscribe_property_config_t unsubscribe_property = {};
    unsubscribe_property.is_share_subscribe = true;
    unsubscribe_property.share_name = "group";
    unsubscribe_property.user_property = user_property.handle;
    const size_t unsubscribe_required_size = mqtt5_msg_unsubscribe_required_size("a/b", &unsubscribe_property);
    auto unsubscribe = unique_msg(mqtt_msg_create(unsubscribe_required_size));
    REQUIRE(unsubscribe != nullptr);
    mqtt5_msg_unsubscribe(unsubscribe.get(), "a/b", 1, &unsubscribe_property);
    REQUIRE(unsubscribe->length > 0);
    REQUIRE(unsubscribe_required_size - unsubscribe->length <= mqtt5_max_slack);
    REQUIRE(mqtt5_msg_unsubscribe_required_size("", nullptr) == 0);
}
