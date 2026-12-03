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

#include "system_threading.h"
#include "system_error.h"

#include "concurrent_hal_fake.h"

#include <catch2/catch.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

namespace particle {

ActiveObjectThreadQueue SystemThread(ActiveObjectConfiguration([]() {}, 10, 0x7FFFFFFF, 50));

} // namespace particle

namespace {

using namespace particle;

std::atomic<bool> countAllocations(false);
std::atomic<size_t> allocationCount(0);

std::atomic<int> syncCallCount(0);

const int QUEUE_FAILURE_RESULT = 1234;

struct Gate {
    std::mutex mutex;
    std::condition_variable cond;
    bool entered = false;
    bool open = false;
};

void startSystemThread() {
    static std::once_flag once;
    std::call_once(once, []() {
        SystemThread.start();
    });
}

int syncCall(int value, bool* onSystemThread) {
    SYSTEM_THREAD_CONTEXT_SYNC(syncCall(value, onSystemThread));
    ++syncCallCount;
    *onSystemThread = SystemThread.isCurrentThread();
    return value * 2;
}

bool boolSyncCall(bool value, bool* onSystemThread) {
    SYSTEM_THREAD_CONTEXT_SYNC_OR_RESULT(boolSyncCall(value, onSystemThread), false);
    ++syncCallCount;
    *onSystemThread = SystemThread.isCurrentThread();
    return !value;
}

int customResultSyncCall(int value, bool* onSystemThread) {
    SYSTEM_THREAD_CONTEXT_SYNC_OR_RESULT(customResultSyncCall(value, onSystemThread), QUEUE_FAILURE_RESULT);
    ++syncCallCount;
    *onSystemThread = SystemThread.isCurrentThread();
    return value * 2;
}

int lambdaSyncCall(int value) {
    SYSTEM_THREAD_CONTEXT_SYNC_CALL_RESULT([=]() {
        return SystemThread.isCurrentThread() ? value * 2 : -1;
    }());
}

int nestedCall(int value) {
    SYSTEM_THREAD_CONTEXT_SYNC(nestedCall(value));
    bool onSystemThread = false;
    return syncCall(value, &onSystemThread) + (onSystemThread ? 1 : 0);
}

int gatedCall(Gate* gate) {
    SYSTEM_THREAD_CONTEXT_SYNC(gatedCall(gate));
    std::unique_lock<std::mutex> lock(gate->mutex);
    gate->entered = true;
    gate->cond.notify_all();
    gate->cond.wait(lock, [gate]() { return gate->open; });
    return 7;
}

} // namespace

void* operator new(size_t size) {
    if (countAllocations) {
        ++allocationCount;
    }
    void* ptr = std::malloc(size ? size : 1);
    if (!ptr) {
        throw std::bad_alloc();
    }
    return ptr;
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, size_t) noexcept {
    std::free(ptr);
}

TEST_CASE("SYSTEM_THREAD_CONTEXT_SYNC") {
    startSystemThread();

    SECTION("runs the call on the system thread and returns its result") {
        bool onSystemThread = false;
        CHECK(syncCall(21, &onSystemThread) == 42);
        CHECK(onSystemThread);
    }

    SECTION("does not allocate memory to hand the call off") {
        bool onSystemThread = false;
        REQUIRE(syncCall(1, &onSystemThread) == 2);
        allocationCount = 0;
        countAllocations = true;
        int result = syncCall(21, &onSystemThread);
        countAllocations = false;
        CHECK(result == 42);
        CHECK(onSystemThread);
        CHECK(allocationCount == 0);
    }

    SECTION("returns the error without running the call if it can't be queued") {
        bool onSystemThread = false;
        int countBefore = syncCallCount;
        test::setQueuePutFailure(true);
        int result = syncCall(21, &onSystemThread);
        test::setQueuePutFailure(false);
        CHECK(result == SYSTEM_ERROR_NO_MEMORY);
        CHECK(syncCallCount == countBefore);
        CHECK_FALSE(onSystemThread);
    }

    SECTION("runs the call inline when called on the system thread") {
        CHECK(nestedCall(5) == 11);
    }

    SECTION("accepts a lambda invoked in place") {
        CHECK(lambdaSyncCall(21) == 42);
    }

    SECTION("ignores stray notifications to the calling thread") {
        Gate gate;
        std::atomic<os_thread_t> caller(nullptr);
        std::atomic<bool> returned(false);
        int first = 0;
        int second = 0;
        bool onSystemThread = false;
        std::thread t([&]() {
            caller = os_thread_current(nullptr);
            first = gatedCall(&gate);
            returned = true;
            second = syncCall(21, &onSystemThread);
        });
        {
            std::unique_lock<std::mutex> lock(gate.mutex);
            gate.cond.wait(lock, [&gate]() { return gate.entered; });
        }
        for (int i = 0; i < 3; ++i) {
            os_thread_notify(caller, nullptr);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK_FALSE(returned);
        {
            std::lock_guard<std::mutex> lock(gate.mutex);
            gate.open = true;
        }
        gate.cond.notify_all();
        t.join();
        CHECK(first == 7);
        CHECK(second == 42);
        CHECK(onSystemThread);
    }

    SECTION("returns each concurrent caller its own result") {
        const int threadCount = 8;
        const int callCount = 1000;
        std::atomic<int> mismatches(0);
        std::vector<std::thread> threads;
        for (int i = 0; i < threadCount; ++i) {
            threads.emplace_back([i, &mismatches]() {
                for (int j = 0; j < callCount; ++j) {
                    const int value = i * callCount + j;
                    bool onSystemThread = false;
                    if (syncCall(value, &onSystemThread) != value * 2 || !onSystemThread) {
                        ++mismatches;
                    }
                }
            });
        }
        for (auto& t: threads) {
            t.join();
        }
        CHECK(mismatches == 0);
    }
}

TEST_CASE("SYSTEM_THREAD_CONTEXT_SYNC_OR_RESULT") {
    startSystemThread();

    SECTION("runs the call on the system thread and returns its result") {
        bool onSystemThread = false;
        CHECK(boolSyncCall(false, &onSystemThread));
        CHECK(onSystemThread);
        onSystemThread = false;
        CHECK(customResultSyncCall(21, &onSystemThread) == 42);
        CHECK(onSystemThread);
    }

    SECTION("does not allocate memory to hand the call off") {
        bool onSystemThread = false;
        REQUIRE(boolSyncCall(false, &onSystemThread));
        allocationCount = 0;
        countAllocations = true;
        bool result = boolSyncCall(false, &onSystemThread);
        countAllocations = false;
        CHECK(result);
        CHECK(onSystemThread);
        CHECK(allocationCount == 0);
    }

    SECTION("returns the given result without running the call if it can't be queued") {
        bool onSystemThread = false;
        int countBefore = syncCallCount;
        test::setQueuePutFailure(true);
        bool boolResult = boolSyncCall(false, &onSystemThread);
        int customResult = customResultSyncCall(21, &onSystemThread);
        test::setQueuePutFailure(false);
        CHECK_FALSE(boolResult);
        CHECK(customResult == QUEUE_FAILURE_RESULT);
        CHECK(syncCallCount == countBefore);
        CHECK_FALSE(onSystemThread);
    }
}
