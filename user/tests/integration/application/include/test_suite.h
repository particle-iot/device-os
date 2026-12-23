/*
 * Copyright (c) 2019 Particle Industries, Inc.  All rights reserved.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation, either
 * version 3 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <memory>
#include <utility>

#include "spark_wiring_network.h"
#include "spark_wiring_logging.h"
#include "request_handler.h"
#include "device_log.h"

#include "system_mode.h"

namespace particle {

#if HAL_PLATFORM_RTL872X
const size_t DEFAULT_DEVICE_LOG_BUFFER_SIZE = 256 * 1024;
#else
const size_t DEFAULT_DEVICE_LOG_BUFFER_SIZE = 8 * 1024;
#endif

// Custom result codes
enum Result {
    STATUS_PASSED = 1,
    STATUS_FAILED = 2,
    STATUS_SKIPPED = 3,
    STATUS_RUNNING = 4,
    STATUS_WAITING = 5,
    RESET_PENDING = 6
};

class TestSuiteConfig {
public:
    static const System_Mode_TypeDef DEFAULT_SYSTEM_MODE = SEMI_AUTOMATIC;
    static const bool DEFAULT_SYSTEM_THREAD_ENABLED = true;

    TestSuiteConfig();

    TestSuiteConfig& systemMode(System_Mode_TypeDef mode);
    System_Mode_TypeDef systemMode() const;

    TestSuiteConfig& systemThreadEnabled(bool enabled);
    bool systemThreadEnabled() const;

    TestSuiteConfig& clearBackupMemory(bool enabled);
    bool clearBackupMemory() const;

    TestSuiteConfig& forceNetwork(network_interface_t network);
    network_interface_t forceNetwork() const;

    TestSuiteConfig& deviceLogEnabled(bool enabled);
    bool deviceLogEnabled() const;

    TestSuiteConfig& deviceLogLevel(LogLevel level);
    LogLevel deviceLogLevel() const;

    TestSuiteConfig& deviceLogFilters(spark::LogCategoryFilters filters);
    const spark::LogCategoryFilters& deviceLogFilters() const;

    TestSuiteConfig& deviceLogBufferSize(size_t size);
    size_t deviceLogBufferSize() const;

private:
    System_Mode_TypeDef systemMode_;
    bool systemThreadEnabled_;
    bool clearBackupMemory_;
    network_interface_t network_;
    bool deviceLogEnabled_;
    LogLevel deviceLogLevel_;
    spark::LogCategoryFilters deviceLogFilters_;
    size_t deviceLogBufferSize_;
};

class TestSuite {
public:
    ~TestSuite();

    int init();
    void destroy();

    void setup();

    RequestHandler* requestHandler();

    int config(const TestSuiteConfig& config);

    static TestSuite* instance();

    network_interface_t network() const;

    // Returns null if collecting of the device log is not enabled
    DeviceLog* deviceLog() const;

private:
    TestSuite();

    RequestHandler reqHandler_;
    std::unique_ptr<DeviceLog> deviceLog_;
    bool inited_;

    int initDeviceLog();
};

inline TestSuiteConfig::TestSuiteConfig() :
        systemMode_(DEFAULT_SYSTEM_MODE),
        systemThreadEnabled_(DEFAULT_SYSTEM_THREAD_ENABLED),
        clearBackupMemory_(false),
        network_(NETWORK_INTERFACE_ALL),
        deviceLogEnabled_(false),
        deviceLogLevel_(LOG_LEVEL_ALL),
        deviceLogBufferSize_(DEFAULT_DEVICE_LOG_BUFFER_SIZE) {
}

inline TestSuiteConfig& TestSuiteConfig::systemMode(System_Mode_TypeDef mode) {
    systemMode_ = mode;
    return *this;
}

inline System_Mode_TypeDef TestSuiteConfig::systemMode() const {
    return systemMode_;
}

inline TestSuiteConfig& TestSuiteConfig::systemThreadEnabled(bool enabled) {
    systemThreadEnabled_ = enabled;
    return *this;
}

inline bool TestSuiteConfig::systemThreadEnabled() const {
    return systemThreadEnabled_;
}

inline TestSuiteConfig& TestSuiteConfig::clearBackupMemory(bool enabled) {
    clearBackupMemory_ = enabled;
    return *this;
}

inline bool TestSuiteConfig::clearBackupMemory() const {
    return clearBackupMemory_;
}

inline TestSuiteConfig& TestSuiteConfig::forceNetwork(network_interface_t network) {
    network_ = network;
    return *this;
}

inline network_interface_t TestSuiteConfig::forceNetwork() const {
    return network_;
}

inline TestSuiteConfig& TestSuiteConfig::deviceLogEnabled(bool enabled) {
    deviceLogEnabled_ = enabled;
    return *this;
}

inline bool TestSuiteConfig::deviceLogEnabled() const {
    return deviceLogEnabled_;
}

inline TestSuiteConfig& TestSuiteConfig::deviceLogLevel(LogLevel level) {
    deviceLogLevel_ = level;
    return *this;
}

inline LogLevel TestSuiteConfig::deviceLogLevel() const {
    return deviceLogLevel_;
}

inline TestSuiteConfig& TestSuiteConfig::deviceLogFilters(spark::LogCategoryFilters filters) {
    deviceLogFilters_ = std::move(filters);
    return *this;
}

inline const spark::LogCategoryFilters& TestSuiteConfig::deviceLogFilters() const {
    return deviceLogFilters_;
}

inline TestSuiteConfig& TestSuiteConfig::deviceLogBufferSize(size_t size) {
    deviceLogBufferSize_ = size;
    return *this;
}

inline size_t TestSuiteConfig::deviceLogBufferSize() const {
    return deviceLogBufferSize_;
}

inline RequestHandler* TestSuite::requestHandler() {
    return &reqHandler_;
}

inline DeviceLog* TestSuite::deviceLog() const {
    return deviceLog_.get();
}

} // namespace particle
