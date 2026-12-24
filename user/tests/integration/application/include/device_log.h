/*
 * Copyright (c) 2026 Particle Industries, Inc.  All rights reserved.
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

#include "spark_wiring_logging.h"
#include "spark_wiring_print.h"
#include "spark_wiring_thread.h"
#include "ringbuffer.h"

namespace particle {

// Category filters are stored and transferred in the format "category1=level1,category2=level2",
// where the levels are the numeric values of LogLevel
int parseLogFilters(const char* str, spark::LogCategoryFilters* filters);
int formatLogFilters(const spark::LogCategoryFilters& filters, char* buf, size_t size);

// Keeps the most recent logging output in RAM until it's read by the test runner
class DeviceLog: private Print {
public:
    DeviceLog(LogLevel level, spark::LogCategoryFilters filters);
    ~DeviceLog();

    int init(size_t size);

    // Size of the data available for reading
    size_t size() const;
    size_t bufferSize() const;
    size_t read(char* data, size_t size);

private:
    std::unique_ptr<char[]> data_;
    services::RingBuffer<char> buf_;
    size_t lost_; // Number of overwritten bytes
    mutable Mutex mutex_;
    spark::StreamLogHandler handler_;

    size_t write(uint8_t b) override;
    size_t write(const uint8_t* data, size_t size) override;
};

inline size_t DeviceLog::bufferSize() const {
    return buf_.size();
}

} // namespace particle
