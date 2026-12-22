/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <catch2/catch_test_macros.hpp>
#include "test_mqtt_enqueue_publish.hpp"

TEST_CASE("mqtt concurrent enqueue and publish hardware smoke", "[mqtt][concurrency]")
{
    mqtt_test::run_concurrent_enqueue_publish(MQTT_PROTOCOL_V_3_1_1);
}
