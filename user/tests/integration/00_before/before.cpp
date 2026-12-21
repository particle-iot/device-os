/*
 * Copyright (c) 2025 Particle Industries, Inc.  All rights reserved.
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

#define PARTICLE_USE_UNSTABLE_API

#include "application.h"
#include "test.h"
#include "softcrc32.h"
#include "check.h"
#include "storage_hal.h"
#include "dct.h"
#include "str_util.h"
#include "muon_test_util.h"
#include "wifi_config_backup.h"
#include "spark_wiring_json.h"
#include "system_control.h"

#include <memory>

namespace {

const size_t SERVER_KEY_BLOB_SIZE = DCT_ALT_SERVER_PUBLIC_KEY_SIZE + DCT_ALT_SERVER_ADDRESS_SIZE;

static_assert(DCT_ALT_SERVER_ADDRESS_OFFSET == DCT_ALT_SERVER_PUBLIC_KEY_OFFSET + DCT_ALT_SERVER_PUBLIC_KEY_SIZE,
        "Server key and address are expected to be contiguous in the DCT");

bool serverKeyChanged = false;

int getServerKey(ctrl_request* req) {
    CHECK(system_ctrl_alloc_reply_data(req, SERVER_KEY_BLOB_SIZE, nullptr));
    CHECK_TRUE(dct_read_app_data_copy(DCT_ALT_SERVER_PUBLIC_KEY_OFFSET, req->reply_data, SERVER_KEY_BLOB_SIZE) == 0,
            SYSTEM_ERROR_IO);
    return 0;
}

int setServerKey(ctrl_request* req, const JSONString& hex) {
    CHECK_TRUE(hex.size() == SERVER_KEY_BLOB_SIZE * 2, SYSTEM_ERROR_INVALID_ARGUMENT);
    std::unique_ptr<char[]> blob(new(std::nothrow) char[SERVER_KEY_BLOB_SIZE]);
    CHECK_TRUE(blob, SYSTEM_ERROR_NO_MEMORY);
    CHECK_TRUE(fromHex(hex.data(), hex.size(), blob.get(), SERVER_KEY_BLOB_SIZE) == SERVER_KEY_BLOB_SIZE,
            SYSTEM_ERROR_BAD_DATA);
    CHECK_TRUE(dct_write_app_data(blob.get(), DCT_ALT_SERVER_PUBLIC_KEY_OFFSET, SERVER_KEY_BLOB_SIZE) == 0,
            SYSTEM_ERROR_IO);
    serverKeyChanged = true;
    return 0;
}

int serverKeyRequest(ctrl_request* req) {
    const auto data = JSONValue::parse(req->request_data, req->request_size);
    CHECK_TRUE(data.isObject(), SYSTEM_ERROR_BAD_DATA);
    JSONString cmd;
    JSONString hex;
    JSONObjectIterator it(data);
    while (it.next()) {
        if (it.name() == "c") {
            cmd = it.value().toString();
        } else if (it.name() == "d") {
            hex = it.value().toString();
        }
    }
    if (cmd == "K") {
        return getServerKey(req);
    }
    if (cmd == "k") {
        return setServerKey(req, hex);
    }
    return SYSTEM_ERROR_NOT_SUPPORTED;
}

bool getFactoryModule(hal_module_t* factoryModule) {
    // Search the platform modules for the factory module
    hal_system_info_t info = {};
    info.size = sizeof(info);
    const int r = system_info_get_unstable(&info, 0 /* flags */, nullptr /* reserved */);
    if (r != 0) {
        return false;
    }
    SCOPE_GUARD({
        system_info_free_unstable(&info, nullptr /* reserved */);
    });

    for (size_t i = 0; i < info.module_count; ++i) {
        const auto& module = info.modules[i];
        if (module.bounds.store == MODULE_STORE_FACTORY) {
            *factoryModule = module;
            return true;
        }
    }
    return false;
}

enum class FirmwareUpdateStatus {
    NONE,
    STARTED,
    SUCCESS,
    ERROR
};

auto firmwareUpdateStatus = FirmwareUpdateStatus::NONE;
std::atomic<int> firmwareUpdateProgressCount;

void firmwareUpdateEventHandler(system_event_t, int data, void*) {
    switch (data) {
    case firmware_update_begin:
        Test::out->println("firmware_update_begin");
        firmwareUpdateStatus = FirmwareUpdateStatus::STARTED;
        break;
    case firmware_update_complete:
        Test::out->println("firmware_update_complete");
        firmwareUpdateStatus = FirmwareUpdateStatus::SUCCESS;
        break;
    case firmware_update_progress:
        ++firmwareUpdateProgressCount;
        break;
    default:
        Test::out->printlnf("Unexpected firmware update status: %d", data);
        firmwareUpdateStatus = FirmwareUpdateStatus::ERROR;
        break;
    }
}

void prepareForFirmwareUpdate() {
    System.disableReset();
    System.on(firmware_update, firmwareUpdateEventHandler);
    firmwareUpdateStatus = FirmwareUpdateStatus::NONE;
    firmwareUpdateProgressCount = 0;
}

void completeFirmwareUpdate(bool expectSafeMode = false) {
    bool ok = false;
    auto t1 = millis();
    for (;;) {
        Particle.process();
        if (firmwareUpdateStatus == FirmwareUpdateStatus::SUCCESS) {
            ok = true;
            break;
        }
        if (firmwareUpdateStatus == FirmwareUpdateStatus::ERROR) {
            Test::out->println("Firmware update failed");
            break;
        }
        // The JS part of the test waits until the OTA completes so the timeout here is for
        // finalizing the update on the device
        if (millis() - t1 >= 30000) {
            Test::out->println("Firmware update timeout");
            break;
        }
    }
    Test::out->printlnf("firmware_update_progress count: %d", firmwareUpdateProgressCount.load());
    System.off(firmware_update);
    if (ok) {
        if (expectSafeMode) {
            TestRunner::instance()->expectSafeMode();
        } else {
            TestRunner::instance()->expectSystemReset();
        }
    }
    assertTrue(ok);
    System.enableReset();
}

} // namespace

int test_app_ctrl_request_handler(ctrl_request* req) {
    return serverKeyRequest(req);
}

test(00_restore_and_backup_wifi_config) {
#if HAL_PLATFORM_WIFI && !HAL_PLATFORM_WIFI_SCAN_ONLY
    particle::test::WifiConfigBackup suiteBackup(particle::test::WIFI_SUITE_BACKUP);
    particle::test::WifiConfigBackup runBackup(particle::test::TEST_RUN_BACKUP);
    assertTrue(suiteBackup.restore());
    assertTrue(runBackup.restore());
    assertTrue(runBackup.save());
#else
    skip();
#endif // HAL_PLATFORM_WIFI && !HAL_PLATFORM_WIFI_SCAN_ONLY
}

test(01_remove_static_ip) {
    // Easiest way to erase all NETWORK_CONFIG settings, and default to dynamic IP
    unlink("/sys/network.dat");

    expectSystemReset();
    System.reset();
}

test(01a_sync_device_public_key) {
    uint8_t key[DCT_ALT_DEVICE_PUBLIC_KEY_SIZE] = {};
    assertEqual(dct_read_app_data_copy(DCT_ALT_DEVICE_PUBLIC_KEY_OFFSET, key, sizeof(key)), 0);
    char hex[sizeof(key) * 2 + 1] = {};
    toHex(key, sizeof(key), hex, sizeof(hex));
    assertEqual(0, pushMailboxMsg(hex, 5000));
}

test(01b_select_server) {
}

test(01c_connect_to_selected_server) {
    if (!serverKeyChanged) {
        skip();
        return;
    }
    Particle.disconnect(CloudDisconnectOptions().clearSession(true));
    assertTrue(waitFor(Particle.disconnected, 30000));
    Particle.connect();
    assertTrue(waitFor(Particle.connected, HAL_PLATFORM_MAX_CLOUD_CONNECT_TIME));
    serverKeyChanged = false;
}

#if HAL_PLATFORM_ENV
test(02_clear_env) {
    System.clearEnv(false /* reset */);
    unlink("/sys/env_app");
    unlink("/sys/env_app.staged");
    unlink("/sys/env_snapshot");
    unlink("/sys/env_snapshot.staged");

    expectSystemReset();
    System.reset();
}

#endif // HAL_PLATFORM_ENV

#if HAL_PLATFORM_ENV
test(03_restore_cloud_after_env_clear) {
    Particle.disconnect(CloudDisconnectOptions().clearSession(true));
    Particle.connect();
    assertTrue(waitFor(Particle.connected, HAL_PLATFORM_MAX_CLOUD_CONNECT_TIME));
}

#endif // HAL_PLATFORM_ENV

test(04_ota_self_flash_start) {
    prepareForFirmwareUpdate();
    Particle.connect();
    assertTrue(waitFor(Particle.connected, HAL_PLATFORM_MAX_CLOUD_CONNECT_TIME));
}

test(05_ota_self_flash_finalize) {
    completeFirmwareUpdate();
}

test(06_erase_factory_module) {
    // Determine the factory reset module start address from the platform flash modules
    hal_module_t factoryModule = {};
    bool isFactoryModule = getFactoryModule(&factoryModule);
    // Log.info("getFactoryModule(): %d", isFactoryModule);

    if (isFactoryModule) {
#if HAL_PLATFORM_NRF52840 // FIXME for RTL872x-based platforms
        // Erase entire Factory Module
        hal_storage_erase(HAL_STORAGE_ID_EXTERNAL_FLASH, EXTERNAL_FLASH_FAC_ADDRESS, EXTERNAL_FLASH_FAC_LENGTH);
#endif // HAL_PLATFORM_NRF52840
    }
}

test(07_enable_listening_mode) {
    System.disableFeature(FEATURE_DISABLE_LISTENING_MODE);
}

test(08_disable_external_rtc) {
#if HAL_PLATFORM_EXTERNAL_RTC
    assertEqual(ExternalTime.disable(), (int)SYSTEM_ERROR_NONE);
    expectSystemReset();
    System.reset();
#endif
}

test(09_verify_external_rtc_default_state) {
#if HAL_PLATFORM_EXTERNAL_RTC
    const auto status = ExternalTime.status();
    assertTrue(status.valid());
#if HAL_PLATFORM_EXTERNAL_RTC_OPTIONAL
    assertFalse(status.builtIn());
    assertFalse(status.bound());
#else
    assertTrue(status.builtIn());
    assertTrue(status.bound());
#endif
#endif
}

test(10_report_muon_presence) {
#if HAL_PLATFORM_EXTERNAL_RTC_OPTIONAL && HAL_PLATFORM_HW_FORM_FACTOR_SOM
    assertEqual(0, pushMailboxMsg(particle::test::detectMuonBoard() ? "muon=true" : "muon=false", 5000));
#else
    assertEqual(0, pushMailboxMsg("muon=false", 5000));
#endif
}

test(11_configure_muon_board_and_exrtc) {
#if HAL_PLATFORM_EXTERNAL_RTC_OPTIONAL && HAL_PLATFORM_HW_FORM_FACTOR_SOM
    if (!particle::test::detectMuonBoard()) {
        skip();
        return;
    }
    assertEqual(particle::test::configureMuonBoard(false), (int)SYSTEM_ERROR_NONE);
    assertEqual(particle::test::configureMuonExrtc(), (int)SYSTEM_ERROR_NONE);
    expectSystemReset();
    System.reset();
#endif
}

test(12_verify_muon_exrtc_configuration) {
#if HAL_PLATFORM_EXTERNAL_RTC_OPTIONAL && HAL_PLATFORM_HW_FORM_FACTOR_SOM
    if (!particle::test::detectMuonBoard()) {
        skip();
        return;
    }
    const auto status = ExternalTime.status();
    assertTrue(status.valid());
    assertTrue(status.bound());
    assertTrue(status.present());
    assertTrue(status.ready());
#endif
}
