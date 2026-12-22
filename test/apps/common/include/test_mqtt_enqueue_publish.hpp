/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "mqtt_client.h"

namespace mqtt_test
{

void run_concurrent_enqueue_publish(esp_mqtt_protocol_ver_t protocol);

} // namespace mqtt_test
