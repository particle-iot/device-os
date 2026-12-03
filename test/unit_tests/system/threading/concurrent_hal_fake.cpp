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

#include "concurrent_hal_fake.h"

#include "concurrent_hal.h"
#include "rng_hal.h"
#include "panic.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {

struct FakeThread {
    std::mutex mutex;
    std::condition_variable cond;
    uint32_t notifyCount = 0;
};

struct FakeQueue {
    std::mutex mutex;
    std::condition_variable cond;
    std::vector<uint8_t> items;
    size_t itemSize = 0;
    size_t capacity = 0;
    size_t head = 0;
    size_t count = 0;
};

thread_local FakeThread* currentThread = nullptr;

std::atomic<bool> putFailure(false);
std::atomic<bool> parkRequested(false);

std::mutex& stateMutex() {
    static auto m = new std::mutex();
    return *m;
}

std::condition_variable& parkCond() {
    static auto c = new std::condition_variable();
    return *c;
}

std::vector<FakeQueue*>& queues() {
    static auto q = new std::vector<FakeQueue*>();
    return *q;
}

size_t createdThreads = 0;
size_t parkedThreads = 0;

FakeThread* current() {
    if (!currentThread) {
        currentThread = new FakeThread();
    }
    return currentThread;
}

template<typename PredicateT>
bool waitFor(std::condition_variable& cond, std::unique_lock<std::mutex>& lock, system_tick_t ms, PredicateT pred) {
    if (ms == CONCURRENT_WAIT_FOREVER) {
        cond.wait(lock, pred);
        return true;
    }
    return cond.wait_for(lock, std::chrono::milliseconds(ms), pred);
}

} // namespace

namespace particle::test {

void setQueuePutFailure(bool fail) {
    putFailure = fail;
}

void parkThreads() {
    std::vector<FakeQueue*> qs;
    {
        std::lock_guard<std::mutex> lock(stateMutex());
        qs = queues();
    }
    parkRequested = true;
    for (auto q: qs) {
        std::lock_guard<std::mutex> lock(q->mutex);
        q->cond.notify_all();
    }
    std::unique_lock<std::mutex> lock(stateMutex());
    parkCond().wait(lock, []() {
        return parkedThreads == createdThreads;
    });
}

} // namespace particle::test

os_result_t os_thread_create(os_thread_t* result, const char* name, os_thread_prio_t priority, os_thread_fn_t fun,
        void* thread_param, size_t stack_size) {
    auto t = new FakeThread();
    {
        std::lock_guard<std::mutex> lock(stateMutex());
        ++createdThreads;
    }
    *result = t;
    std::thread([t, fun, thread_param]() {
        currentThread = t;
        fun(thread_param);
    }).detach();
    return 0;
}

os_thread_t os_thread_current(void* reserved) {
    return current();
}

bool os_thread_is_current(os_thread_t thread) {
    return thread && thread == currentThread;
}

os_result_t os_thread_yield(void) {
    std::this_thread::yield();
    return 0;
}

os_thread_notify_t os_thread_wait(system_tick_t ms, void* reserved) {
    auto t = current();
    std::unique_lock<std::mutex> lock(t->mutex);
    if (!waitFor(t->cond, lock, ms, [t]() { return t->notifyCount > 0; })) {
        return nullptr;
    }
    auto prev = t->notifyCount--;
    return reinterpret_cast<os_thread_notify_t>(static_cast<uintptr_t>(prev));
}

int os_thread_notify(os_thread_t thread, void* reserved) {
    auto t = static_cast<FakeThread*>(thread);
    std::lock_guard<std::mutex> lock(t->mutex);
    ++t->notifyCount;
    t->cond.notify_all();
    return 0;
}

int os_queue_create(os_queue_t* queue, size_t item_size, size_t item_count, void* reserved) {
    auto q = new FakeQueue();
    q->items.resize(item_size * item_count);
    q->itemSize = item_size;
    q->capacity = item_count;
    {
        std::lock_guard<std::mutex> lock(stateMutex());
        queues().push_back(q);
    }
    *queue = q;
    return 0;
}

int os_queue_put(os_queue_t queue, const void* item, system_tick_t delay, void* reserved) {
    if (putFailure) {
        return 1;
    }
    auto q = static_cast<FakeQueue*>(queue);
    std::unique_lock<std::mutex> lock(q->mutex);
    if (!waitFor(q->cond, lock, delay, [q]() { return q->count < q->capacity; })) {
        return 1;
    }
    std::memcpy(&q->items[((q->head + q->count) % q->capacity) * q->itemSize], item, q->itemSize);
    ++q->count;
    q->cond.notify_all();
    return 0;
}

int os_queue_take(os_queue_t queue, void* item, system_tick_t delay, void* reserved) {
    auto q = static_cast<FakeQueue*>(queue);
    std::unique_lock<std::mutex> lock(q->mutex);
    if (!waitFor(q->cond, lock, delay, [q]() { return q->count > 0 || parkRequested; })) {
        return 1;
    }
    if (parkRequested) {
        {
            std::lock_guard<std::mutex> stateLock(stateMutex());
            ++parkedThreads;
        }
        parkCond().notify_all();
        q->cond.wait(lock, []() { return false; });
    }
    std::memcpy(item, &q->items[q->head * q->itemSize], q->itemSize);
    q->head = (q->head + 1) % q->capacity;
    --q->count;
    q->cond.notify_all();
    return 0;
}

uint32_t HAL_RNG_GetRandomNumber(void) {
    return 0;
}

void panic_ext(const PanicData* data, void* reserved) {
    std::abort();
}
