/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstdint>
#include <semaphore>
#include <thread>

namespace mqtt_test
{

class LocalBroker
{
public:
    LocalBroker();
    ~LocalBroker();

    LocalBroker(const LocalBroker &) = delete;
    LocalBroker &operator=(const LocalBroker &) = delete;

    bool stop();

    static constexpr const char *uri()
    {
        return URI;
    }

    static constexpr const char *HOST = "127.0.0.1";
    static constexpr uint16_t PORT = 1884;
    static constexpr const char *URI = "mqtt://127.0.0.1:1884";

private:
    bool start_internal();

    std::binary_semaphore done{0};
    std::thread thread;
    bool owns_slot{false};
};

} // namespace mqtt_test
