/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#define MQTT_LOCAL_BROKER_HOST "127.0.0.1"
#define MQTT_LOCAL_BROKER_PORT 1884
#define MQTT_LOCAL_BROKER_URI  "mqtt://127.0.0.1:1884"

void test_mqtt_local_broker_start(void);

void test_mqtt_local_broker_stop(void);
