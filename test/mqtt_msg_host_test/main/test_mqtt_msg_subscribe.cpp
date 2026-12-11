/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "test_mqtt_msg_utils.hpp"
#include <catch2/catch_test_macros.hpp>
#include <rapidcheck.h>
#include <rapidcheck/catch.h>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include "mqtt5_msg.h"
#include "mqtt_msg.h"
}

using namespace mqtt_msg_test;

namespace
{

struct subscription {
    std::string_view filter;
    int qos;
};

constexpr auto subscriptions = std::array{
    subscription{"sensor/one", 0},
    subscription{"sensor/+", 1},
    subscription{"system/#", 2},
};

auto mqtt_topics()
{
    auto topics = std::array<esp_mqtt_topic_t, subscriptions.size()> {};

    for (auto i = size_t{0}; i < topics.size(); ++i) {
        topics[i] = {subscriptions[i].filter.data(), subscriptions[i].qos};
    }

    return topics;
}

constexpr auto subscriptions_wire_length = []()
{
    auto length = size_t{0};

    for (const auto &subscription : subscriptions) {
        length += 2 + subscription.filter.size() + 1;
    }

    return length;
}();

void assert_encoded_subscriptions(const mqtt_message_t *encoded, size_t offset)
{
    for (const auto &subscription : subscriptions) {
        const auto filter_length = (encoded->data[offset] << 8) | encoded->data[offset + 1];
        offset += 2;
        REQUIRE(filter_length == subscription.filter.size());
        REQUIRE(as_string_view(encoded->data + offset, filter_length) == subscription.filter);
        offset += filter_length;
        REQUIRE(encoded->data[offset++] == subscription.qos);
    }

    REQUIRE(offset == encoded->length);
}

} // namespace

TEST_CASE("mqtt3 subscribe preserves topic filters, QoS values, and packet id")
{
    const auto topics = mqtt_topics();
    const auto buffer_size = mqtt_fixed_header_size + 2 + subscriptions_wire_length;
    auto message = unique_msg(mqtt_msg_create(buffer_size));
    REQUIRE(message != nullptr);
    constexpr auto message_id = uint16_t{42};
    auto *encoded = mqtt_msg_subscribe(message.get(), topics.data(), topics.size(), message_id);
    REQUIRE(encoded->length > 0);
    REQUIRE(mqtt_get_type(encoded->data) == MQTT_MSG_TYPE_SUBSCRIBE);
    REQUIRE(mqtt_has_valid_msg_hdr(encoded->data, encoded->length) == 1);
    REQUIRE(mqtt_get_id(encoded->data, encoded->length) == message_id);
    auto fixed_header_size = 0;
    mqtt_get_total_length(encoded->data, encoded->length, &fixed_header_size);
    assert_encoded_subscriptions(encoded, static_cast<size_t>(fixed_header_size) + 2);
    REQUIRE(mqtt_msg_subscribe(message.get(), topics.data(), topics.size(), 0)->length == 0);
    auto short_message = unique_msg(mqtt_msg_create(buffer_size - 1));
    REQUIRE(short_message != nullptr);
    REQUIRE(mqtt_msg_subscribe(
                short_message.get(), topics.data(), topics.size(), message_id)->length == 0);
}

TEST_CASE("mqtt5 subscribe preserves topic filters, QoS values, and packet id")
{
    const auto topics = mqtt_topics();
    const auto buffer_size = mqtt_fixed_header_size + 2 + 1 + subscriptions_wire_length;
    auto message = unique_msg(mqtt_msg_create(buffer_size));
    REQUIRE(message != nullptr);
    constexpr auto message_id = uint16_t{42};
    auto *encoded = mqtt5_msg_subscribe(
                        message.get(), topics.data(), topics.size(), message_id, nullptr);
    REQUIRE(encoded->length > 0);
    REQUIRE(mqtt_get_type(encoded->data) == MQTT_MSG_TYPE_SUBSCRIBE);
    REQUIRE(mqtt_has_valid_msg_hdr(encoded->data, encoded->length) == 1);
    REQUIRE(mqtt5_get_id(encoded->data, encoded->length) == message_id);
    auto fixed_header_size = 0;
    mqtt_get_total_length(encoded->data, encoded->length, &fixed_header_size);
    auto offset = static_cast<size_t>(fixed_header_size) + 2;
    REQUIRE(encoded->data[offset++] == 0);
    assert_encoded_subscriptions(encoded, offset);
    REQUIRE(mqtt5_msg_subscribe(
                message.get(), topics.data(), topics.size(), 0, nullptr)->length == 0);
    auto short_message = unique_msg(mqtt_msg_create(buffer_size - 1));
    REQUIRE(short_message != nullptr);
    REQUIRE(mqtt5_msg_subscribe(
                short_message.get(), topics.data(), topics.size(), message_id, nullptr)->length == 0);
}

TEST_CASE("mqtt5_msg_subscribe encodes shared subscription topic without truncation")
{
    const auto topic = esp_mqtt_topic_t{.filter = "a/b", .qos = 1};
    auto property = esp_mqtt5_subscribe_property_config_t{};
    property.is_share_subscribe = true;
    property.share_name = "group";
    auto message = unique_msg(mqtt_msg_create(64));
    REQUIRE(message != nullptr);
    auto *encoded = mqtt5_msg_subscribe(message.get(), &topic, 1, 1, &property);
    REQUIRE(encoded->length > 0);
    const auto expected = std::string_view{"\x00\x10$share/group/a/b", 18};
    REQUIRE(as_string_view(encoded->data, encoded->length).find(expected) != std::string_view::npos);
}

TEST_CASE("mqtt_msg_subscribe_required_size and mqtt5_msg_subscribe_required_size fit the encoded packet")
{
    static constexpr size_t max_slack = 3;
    rc::prop("subscribe fits its required size", []() {
        const int topic_count = *rc::gen::inRange(1, 5);
        std::vector<std::string> filters;
        std::vector<esp_mqtt_topic_t> topics;

        for (int i = 0; i < topic_count; ++i) {
            filters.push_back(generate_bytes(*rc::gen::inRange(1, 200), 1, 127));
        }

        for (const std::string &filter : filters) {
            topics.push_back({.filter = filter.c_str(), .qos = *rc::gen::inRange(0, 3)});
        }

        const size_t subscribe_required_size = mqtt_msg_subscribe_required_size(topics.data(), topic_count);
        auto subscribe = unique_msg(mqtt_msg_create(subscribe_required_size));
        RC_ASSERT(subscribe != nullptr);
        mqtt_msg_subscribe(subscribe.get(), topics.data(), topic_count, 1);
        RC_ASSERT(subscribe->length > 0);
        RC_ASSERT(subscribe_required_size - subscribe->length <= max_slack);
    });
    esp_mqtt_topic_t missing_filter = {.filter = nullptr, .qos = 0};
    esp_mqtt_topic_t empty_filter = {.filter = "", .qos = 0};
    REQUIRE(mqtt_msg_subscribe_required_size(&missing_filter, 1) == 0);
    REQUIRE(mqtt_msg_subscribe_required_size(&empty_filter, 1) == 0);
    REQUIRE(mqtt_msg_subscribe_required_size(&empty_filter, 0) == 0);
    constexpr size_t mqtt5_max_slack = 6;
    const std::string long_value(200, 'v');
    user_properties user_property;
    REQUIRE(mqtt5_msg_set_user_property(user_property.out(), "key", 3, long_value.c_str(), long_value.size()) == ESP_OK);
    REQUIRE(mqtt5_msg_set_user_property(user_property.out(), "k2", 2, "v2", 2) == ESP_OK);
    const esp_mqtt_topic_t topics[] = {{.filter = "a/b", .qos = 1}, {.filter = "c/#", .qos = 2}};
    esp_mqtt5_subscribe_property_config_t subscribe_property = {};
    subscribe_property.subscribe_id = 1000;
    subscribe_property.no_local_flag = true;
    subscribe_property.retain_handle = 1;
    subscribe_property.is_share_subscribe = true;
    subscribe_property.share_name = "group";
    subscribe_property.user_property = user_property.handle;
    const size_t subscribe_required_size = mqtt5_msg_subscribe_required_size(topics, 2, &subscribe_property);
    auto subscribe = unique_msg(mqtt_msg_create(subscribe_required_size));
    REQUIRE(subscribe != nullptr);
    mqtt5_msg_subscribe(subscribe.get(), topics, 2, 1, &subscribe_property);
    REQUIRE(subscribe->length > 0);
    REQUIRE(subscribe_required_size - subscribe->length <= mqtt5_max_slack);
    subscribe_property.share_name = nullptr;
    REQUIRE(mqtt5_msg_subscribe_required_size(topics, 2, &subscribe_property) == 0);
    REQUIRE(mqtt5_msg_subscribe_required_size(topics, 0, &subscribe_property) == 0);
}
