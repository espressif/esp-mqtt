/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "test_mqtt_local_broker.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mosq_broker.h"
#include "unity.h"

#define LOCAL_BROKER_READY_TIMEOUT_MS 5000
#define LOCAL_BROKER_STOP_TIMEOUT_MS  10000

static SemaphoreHandle_t s_broker_done;
static bool s_broker_running;

static bool probe_local_listener(bool nonblocking)
{
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);

    if (sock < 0) {
        return false;
    }

    if (nonblocking) {
        int flags = fcntl(sock, F_GETFL, 0);

        if (flags >= 0) {
            fcntl(sock, F_SETFL, flags | O_NONBLOCK);
        }
    }

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(MQTT_LOCAL_BROKER_PORT),
    };

    inet_pton(AF_INET, MQTT_LOCAL_BROKER_HOST, &addr.sin_addr);

    int rc = connect(sock, (struct sockaddr *)&addr, sizeof(addr));

    close(sock);

    return rc == 0;
}

static void local_broker_task(void *arg)
{
    (void)arg;
    struct mosq_broker_config cfg = {
        .host = MQTT_LOCAL_BROKER_HOST,
        .port = MQTT_LOCAL_BROKER_PORT,
    };
    mosq_broker_run(&cfg);
    xSemaphoreGive(s_broker_done);
    vTaskDelete(NULL);
}

void test_mqtt_local_broker_start(void)
{
    TEST_ASSERT_FALSE(s_broker_running);
    s_broker_done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_broker_done);
    /* Run above client/producer priorities (4..6) so loopback I/O is never starved. */
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(local_broker_task, "mosq_local", 8192, NULL, 7, NULL));
    s_broker_running = true;
    int attempts = LOCAL_BROKER_READY_TIMEOUT_MS / 20;

    for (int i = 0; i < attempts; i++) {
        TEST_ASSERT_EQUAL(pdFALSE, xSemaphoreTake(s_broker_done, 0));

        if (probe_local_listener(false)) {
            return;
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }

    test_mqtt_local_broker_stop();
    TEST_FAIL_MESSAGE("Timed out waiting for local mosquitto listener");
}

void test_mqtt_local_broker_stop(void)
{
    if (!s_broker_running) {
        return;
    }

    mosq_broker_stop();
    /* Wake mux_poll immediately instead of waiting for mosquitto's poll timeout. */
    (void)probe_local_listener(true);
    BaseType_t stopped = xSemaphoreTake(s_broker_done, pdMS_TO_TICKS(LOCAL_BROKER_STOP_TIMEOUT_MS));
    /* Yield so the FreeRTOS idle task reaps local_broker_task's TCB/stack before leak evaluation. */
    vTaskDelay(pdMS_TO_TICKS(50));
    vSemaphoreDelete(s_broker_done);
    s_broker_done = NULL;
    s_broker_running = false;
    TEST_ASSERT_EQUAL(pdTRUE, stopped);
}
