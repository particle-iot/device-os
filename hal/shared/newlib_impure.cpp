/*
 * Copyright (c) 2020 Particle Industries, Inc.  All rights reserved.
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

#include "newlib_impure.h"

#if HAL_PLATFORM_NEWLIB

#include "concurrent_hal.h"
#include "interrupts_hal.h"
#include "rng_hal.h"
#include "atomic_section.h"
#include "intrusive_list.h"

#include <FreeRTOS.h>

#include <string.h>

namespace {

using namespace particle;

newlib_impure_cb s_impure_cb = nullptr;
void* s_impure_cb_ctx = nullptr;
IntrusiveList<newlib_tls_block> s_unseeded;
bool s_seed_on_create = false;

void seed(newlib_tls_block* tls, uint32_t value) {
    _REENT_RAND_NEXT(&tls->reent) = value;
}

bool can_call_rng() {
    return !hal_interrupt_is_isr() && !hal_interrupt_is_irq_masked(PendSV_IRQn) &&
            os_scheduler_get_state(nullptr) == OS_SCHEDULER_STATE_RUNNING;
}

} // anonymous

void newlib_impure_ptr_callback(newlib_impure_cb cb, void* ctx) {
    os_thread_scheduling(false, nullptr);
    s_impure_cb = cb;
    s_impure_cb_ctx = ctx;
    os_thread_scheduling(true, nullptr);
    if (cb) {
        cb(_impure_ptr, sizeof(struct _reent), NEWLIB_VERSION_NUM, ctx);
    }
}

void newlib_impure_ptr_change(struct _reent* r) {
    if (s_impure_cb) {
        s_impure_cb(r, sizeof(struct _reent), NEWLIB_VERSION_NUM, s_impure_cb_ctx);
    }
    newlib_impure_ptr_change_module(r, sizeof(struct _reent), NEWLIB_VERSION_NUM);
}

__attribute__((weak)) void newlib_impure_ptr_change_module(struct _reent* r, size_t size, uint32_t version) {
    // Default implementation
}

void newlib_tls_init(newlib_tls_block* tls) {
    struct _reent* r = &tls->reent;
    _REENT_INIT_PTR(r);
#ifdef _REENT_SMALL
    r->_r48 = &tls->rand48;
    _REENT_INIT_RAND48(r);
#endif
    tls->next = nullptr;
    const bool can_seed = can_call_rng();
    bool pending = false;
    ATOMIC_BLOCK() {
        if (!s_seed_on_create || !can_seed) {
            s_unseeded.pushFront(tls);
            return;
        }
        pending = s_unseeded.front() != nullptr;
    }
    seed(tls, HAL_RNG_GetRandomNumber());
    if (pending) {
        newlib_tls_seed_unseeded();
    }
}

void newlib_tls_deinit(newlib_tls_block* tls) {
    ATOMIC_BLOCK() {
        s_unseeded.pop(tls);
    }
#ifdef _REENT_SMALL
    tls->reent._r48 = nullptr;
#endif
    _reclaim_reent(&tls->reent);
}

void newlib_tls_seed_unseeded(void) {
    for (;;) {
        ATOMIC_BLOCK() {
            if (!s_unseeded.front()) {
                s_seed_on_create = true;
                return;
            }
        }
        const uint32_t value = HAL_RNG_GetRandomNumber();
        ATOMIC_BLOCK() {
            const auto tls = s_unseeded.popFront();
            if (tls) {
                seed(tls, value);
            }
        }
    }
}

void newlib_tls_seed_pending(void) {
    if (!s_unseeded.front() || !s_seed_on_create || !can_call_rng()) {
        return;
    }
    newlib_tls_seed_unseeded();
}

#endif // HAL_PLATFORM_NEWLIB
