/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "test_mqtt_local_broker.hpp"
#include <arpa/inet.h>
#include <chrono>
#include <exception>
#include <fcntl.h>
#include <mutex>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <catch2/catch_test_macros.hpp>
#include "esp_netif.h"
#include "esp_pthread.h"
#include "mosq_broker.h"

namespace mqtt_test
{

namespace
{

constexpr int READY_TIMEOUT_MS = 5000;
constexpr uint32_t STOP_TIMEOUT_MS = 10000;

class ScopedFd
{
public:
    explicit ScopedFd(int fd) : fd(fd)
    {
    }

    ScopedFd(const ScopedFd &) = delete;
    ScopedFd &operator=(const ScopedFd &) = delete;

    ~ScopedFd()
    {
        if (fd >= 0) {
            close(fd);
        }
    }

    int get() const
    {
        return fd;
    }

    explicit operator bool() const
    {
        return fd >= 0;
    }

private:
    int fd{-1};
};

struct BrokerSlot {
    std::mutex mutex{};
    bool active{false};
};

BrokerSlot &broker_slot()
{
    static BrokerSlot s_slot;
    return s_slot;
}

bool acquire_broker_slot()
{
    auto &slot = broker_slot();
    std::lock_guard<std::mutex> lock(slot.mutex);

    if (slot.active) {
        return false;
    }

    slot.active = true;
    return true;
}

void release_broker_slot()
{
    auto &slot = broker_slot();
    std::lock_guard<std::mutex> lock(slot.mutex);
    slot.active = false;
}

bool probe_local_listener(bool nonblocking)
{
    ScopedFd sock(socket(AF_INET, SOCK_STREAM, IPPROTO_IP));

    if (!sock) {
        return false;
    }

    if (nonblocking) {
        int flags = fcntl(sock.get(), F_GETFL, 0);

        if (flags >= 0) {
            fcntl(sock.get(), F_SETFL, flags | O_NONBLOCK);
        }
    }

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(LocalBroker::PORT);
    inet_pton(AF_INET, LocalBroker::HOST, &addr.sin_addr);
    return connect(sock.get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0;
}

} // namespace

LocalBroker::LocalBroker()
{
    REQUIRE(start_internal());
}

bool LocalBroker::start_internal()
{
    if (esp_netif_init() != ESP_OK) {
        return false;
    }

    if (!acquire_broker_slot()) {
        return false;
    }

    owns_slot = true;
    /* Run above client/producer priorities (4..6) so loopback I/O is never starved. */
    esp_pthread_cfg_t pthread_cfg = esp_pthread_get_default_config();
    pthread_cfg.thread_name = "mosq_local";
    pthread_cfg.stack_size = 8192;
    pthread_cfg.prio = 7;

    if (esp_pthread_set_cfg(&pthread_cfg) != ESP_OK) {
        release_broker_slot();
        owns_slot = false;
        return false;
    }

    thread = std::thread([this] {
        mosq_broker_config cfg = {};
        cfg.host = HOST;
        cfg.port = PORT;
        mosq_broker_run(&cfg);
        done.release();
    });
    constexpr int attempts = READY_TIMEOUT_MS / 20;

    for (int i = 0; i < attempts; ++i) {
        if (done.try_acquire()) {
            thread.join();
            release_broker_slot();
            owns_slot = false;
            return false;
        }

        if (probe_local_listener(false)) {
            return true;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    (void)stop();
    return false;
}

bool LocalBroker::stop()
{
    bool ok = true;

    if (thread.joinable()) {
        mosq_broker_stop();
        /* Wake mux_poll immediately instead of waiting for mosquitto's poll timeout. */
        (void)probe_local_listener(true);
        ok = done.try_acquire_for(std::chrono::milliseconds(STOP_TIMEOUT_MS));

        if (ok) {
            thread.join();
        }
    }

    if (owns_slot) {
        release_broker_slot();
        owns_slot = false;
    }

    return ok;
}

LocalBroker::~LocalBroker()
{
    bool stopped = stop();

    if (std::uncaught_exceptions() == 0) {
        CHECK(stopped);
    }

    if (thread.joinable()) {
        thread.join();
    }
}

} // namespace mqtt_test
