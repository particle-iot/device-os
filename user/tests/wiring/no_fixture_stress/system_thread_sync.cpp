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

#include "application.h"
#include "unit-test/unit-test.h"
#include "coap_api.h"

#include <atomic>

test(SYSTEM_08_1_system_thread_calls_from_concurrent_threads_and_timer) {
    Particle.disconnect();
    Network.disconnect();
    assertTrue(waitFor(Particle.disconnected, 30000));

    const int callCount = 500;
    const os_thread_prio_t priorities[] = {
        OS_THREAD_PRIORITY_DEFAULT - 1,
        OS_THREAD_PRIORITY_DEFAULT,
        OS_THREAD_PRIORITY_DEFAULT + 1
    };
    const size_t threadCount = sizeof(priorities) / sizeof(priorities[0]);

    const system_tick_t lastSync = Particle.timeSyncedLast();
    std::atomic<int> failures(0);
    auto callLoop = [&failures, lastSync]() {
        for (int i = 0; i < callCount; ++i) {
            if (coap_cancel_request(i + 1, nullptr) != 0) {
                ++failures;
            }
            if (Particle.timeSyncedLast() != lastSync) {
                ++failures;
            }
        }
    };

    std::atomic<bool> timerDone(false);
    Timer timer(1, [&callLoop, &timerDone]() {
        callLoop();
        timerDone = true;
    }, true);
    bool timerStarted = timer.start();

    Thread* threads[threadCount] = {};
    size_t started = 0;
    for (size_t i = 0; i < threadCount; ++i) {
        threads[i] = new Thread("coap_sync", callLoop, priorities[i]);
        if (threads[i] && threads[i]->isValid()) {
            ++started;
        }
    }
    callLoop();
    for (size_t i = 0; i < threadCount; ++i) {
        if (threads[i]) {
            threads[i]->join();
            delete threads[i];
        }
    }
    const auto t1 = millis();
    while (timerStarted && !timerDone && millis() - t1 < 30000) {
        delay(10);
    }
    timer.dispose();

    assertTrue(timerStarted);
    assertTrue(timerDone.load());
    assertEqual(started, threadCount);
    assertEqual(failures.load(), 0);
}
