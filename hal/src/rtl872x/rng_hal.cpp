/*
 * Copyright (c) 2018 Particle Industries, Inc.  All rights reserved.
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

#include "rng_hal.h"

#include "backup_ram_hal.h"
#include "check.h"
#include "entropy_hal.h"
#include "interrupts_hal.h"
#include "platform_headers.h"
#include "scope_guard.h"
#include "service_debug.h"
#include "static_recursive_mutex.h"

#include <mbedtls/ctr_drbg.h>

#include <mutex>
#include <string.h>

namespace {

const size_t ENTROPY_SIZE = 128;
const size_t RETAINED_SEED_SIZE = 32;
const size_t REFRESH_SIZE = 8;
const int ENTROPY_READ_ATTEMPTS = 3;
const int RESEED_INTERVAL = 1000000;
const uint32_t RETAINED_SEED_MAGIC = 0x524e4753;
const uint8_t RETAINED_SEED_VERSION = 2;

struct RetainedSeed {
    uint32_t magic;
    uint8_t version;
    uint8_t reserved[3];
    uint8_t data[RETAINED_SEED_SIZE];
};

static_assert(sizeof(RetainedSeed) == 40, "Invalid retained seed size");
static_assert(alignof(RetainedSeed) == 4, "Invalid retained seed alignment");

__attribute__((section(".retained_rng_seed"))) RetainedSeed runtimeSeed;
retained_system RetainedSeed backupSeed;

mbedtls_ctr_drbg_context drbg = {};
StaticRecursiveMutex drbgMutex;
uint8_t seedMaterial[ENTROPY_SIZE] = {};
bool seedMaterialReady = false;
bool drbgReady = false;

int readEntropy(uint8_t* data, size_t size, size_t sampleCount) {
    int ret = SYSTEM_ERROR_NONE;
    for (int attempt = 0; attempt < ENTROPY_READ_ATTEMPTS; ++attempt) {
        ret = hal_entropy_read(data, size, sampleCount);
        if (!ret) {
            return ret;
        }
    }
    return ret;
}

int entropyPoll(void*, unsigned char* data, size_t size) {
    if (seedMaterialReady) {
        CHECK_TRUE(size == sizeof(seedMaterial), SYSTEM_ERROR_INVALID_ARGUMENT);
        memcpy(data, seedMaterial, size);
        seedMaterialReady = false;
        return SYSTEM_ERROR_NONE;
    }
    const int ret = readEntropy(data, size, size * 8);
    if (ret) {
        LOG(ERROR, "rng: reseed entropy read failed: %d", ret);
        memset(data, 0, size);
    }
    return SYSTEM_ERROR_NONE;
}

int reseedDrbg() {
    SCOPE_GUARD({
        memset(seedMaterial, 0, sizeof(seedMaterial));
    });
    CHECK(readEntropy(seedMaterial, sizeof(seedMaterial), sizeof(seedMaterial) * 8));
    seedMaterialReady = true;
    return mbedtls_ctr_drbg_reseed(&drbg, nullptr, 0);
}

bool isSeedValid(const RetainedSeed& seed) {
    return seed.magic == RETAINED_SEED_MAGIC && seed.version == RETAINED_SEED_VERSION;
}

int generateSeed(RetainedSeed& seed) {
    seed.magic = 0;
    CHECK(mbedtls_ctr_drbg_random(&drbg, seed.data, sizeof(seed.data)));
    seed.version = RETAINED_SEED_VERSION;
    seed.magic = RETAINED_SEED_MAGIC;
    return SYSTEM_ERROR_NONE;
}

int initDrbg() {
    if (drbgReady) {
        return SYSTEM_ERROR_NONE;
    }

    memset(seedMaterial, 0, sizeof(seedMaterial));
    SCOPE_GUARD({
        memset(seedMaterial, 0, sizeof(seedMaterial));
    });
    const bool haveRuntimeSeed = isSeedValid(runtimeSeed);
    const bool haveBackupSeed = isSeedValid(backupSeed);
    if (haveRuntimeSeed || haveBackupSeed) {
        memcpy(seedMaterial, haveRuntimeSeed ? runtimeSeed.data : backupSeed.data, RETAINED_SEED_SIZE);
        runtimeSeed.magic = 0;
        const int ret = readEntropy(seedMaterial + RETAINED_SEED_SIZE, REFRESH_SIZE, REFRESH_SIZE * 8);
        if (ret) {
            LOG(ERROR, "rng: entropy refresh failed: %d", ret);
            memset(seedMaterial + RETAINED_SEED_SIZE, 0, REFRESH_SIZE);
        }
    } else {
        const int ret = readEntropy(seedMaterial, sizeof(seedMaterial), sizeof(seedMaterial) * 8);
        if (ret) {
            PANIC_WITH_EXTRA(AssertionFailure, ret, "rng: entropy read failed");
            return ret;
        }
    }
    seedMaterialReady = true;

    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_ctr_drbg_set_entropy_len(&drbg, sizeof(seedMaterial));
    CHECK(mbedtls_ctr_drbg_set_nonce_len(&drbg, 0));
    CHECK(mbedtls_ctr_drbg_seed(&drbg, entropyPoll, nullptr, nullptr, 0));
    mbedtls_ctr_drbg_set_reseed_interval(&drbg, RESEED_INTERVAL);

    if (!haveRuntimeSeed || !haveBackupSeed) {
        CHECK(generateSeed(backupSeed));
        const int ret = hal_backup_ram_sync(nullptr);
        if (ret) {
            LOG(ERROR, "rng: failed to store seed: %d", ret);
            if (!haveRuntimeSeed && haveBackupSeed) {
                CHECK(reseedDrbg());
            }
        }
    }
    CHECK(generateSeed(runtimeSeed));

    drbgReady = true;
    return SYSTEM_ERROR_NONE;
}

uint32_t randomNumber() {
    uint32_t value = 0;
    const int ret = mbedtls_ctr_drbg_random(&drbg, reinterpret_cast<uint8_t*>(&value), sizeof(value));
    if (ret != 0) {
        PANIC_WITH_EXTRA(AssertionFailure, ret, "rng: drbg failure");
    }
    return value;
}

} // anonymous namespace

void HAL_RNG_Configuration() {
    SPARK_ASSERT(initDrbg() == 0);
}

uint32_t HAL_RNG_GetRandomNumber() {
    SPARK_ASSERT(!hal_interrupt_is_isr());
    SPARK_ASSERT(drbgReady);
    std::lock_guard<StaticRecursiveMutex> lk(drbgMutex);
    return randomNumber();
}

int hal_rng_reseed(void* reserved) {
    SPARK_ASSERT(!hal_interrupt_is_isr());
    SPARK_ASSERT(drbgReady);
    std::lock_guard<StaticRecursiveMutex> lk(drbgMutex);
    CHECK(reseedDrbg());
    return generateSeed(runtimeSeed);
}

extern "C" int __wrap_rtw_get_random_bytes(void* data, uint32_t size) {
    CHECK_TRUE(data || !size, SYSTEM_ERROR_INVALID_ARGUMENT);
    SPARK_ASSERT(!hal_interrupt_is_isr());
    SPARK_ASSERT(drbgReady);
    std::lock_guard<StaticRecursiveMutex> lk(drbgMutex);
    auto p = static_cast<uint8_t*>(data);
    for (uint32_t left = size; left; ) {
        const size_t n = left < MBEDTLS_CTR_DRBG_MAX_REQUEST ? left : MBEDTLS_CTR_DRBG_MAX_REQUEST;
        const int ret = mbedtls_ctr_drbg_random(&drbg, p, n);
        if (ret) {
            LOG(ERROR, "rng: drbg failure: %d", ret);
            memset(data, 0, size);
            return SYSTEM_ERROR_UNKNOWN;
        }
        p += n;
        left -= n;
    }
    return SYSTEM_ERROR_NONE;
}
