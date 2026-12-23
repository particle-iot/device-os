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

#include "device_log.h"

#include "check.h"

#include <algorithm>
#include <mutex>
#include <new>

namespace particle {

namespace {

const size_t MAX_LOST_MSG_SIZE = 32;

} // namespace

DeviceLog::DeviceLog() :
        lost_(0),
        handler_(*this, LOG_LEVEL_ALL) {
}

DeviceLog::~DeviceLog() {
    spark::LogManager::instance()->removeHandler(&handler_);
}

int DeviceLog::init(size_t size) {
    data_.reset(new(std::nothrow) char[size]);
    CHECK_TRUE(data_, SYSTEM_ERROR_NO_MEMORY);
    buf_.init(data_.get(), size);
    CHECK_TRUE(spark::LogManager::instance()->addHandler(&handler_), SYSTEM_ERROR_NO_MEMORY);
    return 0;
}

size_t DeviceLog::size() const {
    std::lock_guard<Mutex> lock(mutex_);
    return buf_.data() + (lost_ ? MAX_LOST_MSG_SIZE : 0);
}

size_t DeviceLog::read(char* data, size_t size) {
    std::lock_guard<Mutex> lock(mutex_);
    size_t offs = 0;
    if (lost_) {
        CHECK_TRUE(size >= MAX_LOST_MSG_SIZE, 0);
        offs = snprintf(data, size, "\r\n[%u bytes lost]\r\n", (unsigned)lost_);
        lost_ = 0;
    }
    const size_t n = std::min(size - offs, (size_t)buf_.data());
    buf_.get(data + offs, n);
    return offs + n;
}

size_t DeviceLog::write(uint8_t b) {
    return write(&b, 1);
}

size_t DeviceLog::write(const uint8_t* data, size_t size) {
    std::lock_guard<Mutex> lock(mutex_);
    size_t n = size;
    if (n > buf_.size()) {
        data += n - buf_.size();
        lost_ += n - buf_.size();
        n = buf_.size();
    }
    const size_t space = buf_.space();
    if (n > space) {
        buf_.get(nullptr, n - space);
        lost_ += n - space;
    }
    buf_.put((const char*)data, n);
    return size;
}

} // namespace particle
