#include <memory>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

#include "application.h"

#include "dct.h"
#include "str_util.h"
#include "scope_guard.h"
#include "check.h"
#include "spark_wiring_json.h"
#include "system_control.h"

#include "unit-test/unit-test.h"

namespace {

using namespace particle;

// How long to wait for the device to connect to the cloud
const system_tick_t CONNECT_TIMEOUT = HAL_PLATFORM_MAX_CLOUD_CONNECT_TIME;

// How long to wait for the device to disconnect from the cloud
const system_tick_t DISCONNECT_TIMEOUT = 30 * 1000;

// How long to wait for the key rotation after connecting to the cloud before reconnecting
const system_tick_t KEY_ROTATION_ATTEMPT_TIMEOUT = 30 * 1000;

// Overall time to wait for the key rotation, including the time it takes the user to start it
const system_tick_t KEY_ROTATION_TOTAL_TIMEOUT = 30 * 60 * 1000;

// How long to wait for another key rotation if the new key wasn't accepted
const system_tick_t KEY_ROTATION_RETRY_TIMEOUT = 5 * 60 * 1000;

// File for storing the original private key
const auto ORIGINAL_KEY_FILE = "/usr/test_device_key_rotation_key";

system_tick_t keyRotationTotalTimeout = KEY_ROTATION_TOTAL_TIMEOUT;

bool readKey(size_t offs, size_t size, std::unique_ptr<char[]>& key) {
    key.reset(new(std::nothrow) char[size]);
    if (!key) {
        return false;
    }
    return dct_read_app_data_copy(offs, key.get(), size) == 0;
}

bool readPrivateKey(std::unique_ptr<char[]>& key) {
    return readKey(DCT_ALT_DEVICE_PRIVATE_KEY_OFFSET, DCT_ALT_DEVICE_PRIVATE_KEY_SIZE, key);
}

bool saveOriginalKey() {
    std::unique_ptr<char[]> key;
    if (!readPrivateKey(key)) {
        return false;
    }
    const int fd = open(ORIGINAL_KEY_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return false;
    }
    SCOPE_GUARD({
        close(fd);
    });
    return write(fd, key.get(), DCT_ALT_DEVICE_PRIVATE_KEY_SIZE) == DCT_ALT_DEVICE_PRIVATE_KEY_SIZE;
}

bool loadOriginalKey(std::unique_ptr<char[]>& key) {
    key.reset(new(std::nothrow) char[DCT_ALT_DEVICE_PRIVATE_KEY_SIZE]);
    if (!key) {
        return false;
    }
    const int fd = open(ORIGINAL_KEY_FILE, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    SCOPE_GUARD({
        close(fd);
    });
    return read(fd, key.get(), DCT_ALT_DEVICE_PRIVATE_KEY_SIZE) == DCT_ALT_DEVICE_PRIVATE_KEY_SIZE;
}

bool pushKey(size_t offs, size_t size) {
    std::unique_ptr<char[]> key;
    if (!readKey(offs, size, key)) {
        return false;
    }
    std::unique_ptr<char[]> hex(new(std::nothrow) char[size * 2 + 1]);
    if (!hex) {
        return false;
    }
    toHex(key.get(), size, hex.get(), size * 2 + 1);
    return TestRunner::instance()->pushMailboxMsg(hex.get(), 20000 /* wait */) == 0;
}

// Sends the current private and public keys of the device to the JS part of the test
bool pushKeys() {
    return pushKey(DCT_ALT_DEVICE_PRIVATE_KEY_OFFSET, DCT_ALT_DEVICE_PRIVATE_KEY_SIZE) &&
            pushKey(DCT_ALT_DEVICE_PUBLIC_KEY_OFFSET, DCT_ALT_DEVICE_PUBLIC_KEY_SIZE);
}

bool connect() {
    Particle.connect();
    return waitFor(Particle.connected, CONNECT_TIMEOUT);
}

bool disconnect() {
    Particle.disconnect();
    return waitFor(Particle.disconnected, DISCONNECT_TIMEOUT);
}

bool waitForKeyRotation(system_tick_t timeout) {
    System.disableReset();
    // The key rotation can only start when the device connects to the cloud. The device doesn't
    // know when the user starts the rotation so it reconnects until the rotation results in a
    // pending reset
    Test::out->println("Waiting for the key rotation to start");
    bool pending = false;
    auto t1 = millis();
    while (millis() - t1 < timeout) {
        if (System.resetPending() || (connect() && waitFor(System.resetPending, KEY_ROTATION_ATTEMPT_TIMEOUT))) {
            pending = true;
            break;
        }
        disconnect();
    }
    if (!pending) {
        System.enableReset();
        Test::out->println("Key rotation timeout");
        return false;
    }
    // The device will reset into safe mode to validate the new key and then reset back into normal
    // mode once the key is accepted
    TestRunner::instance()->expectSafeMode();
    System.enableReset();
    t1 = millis();
    while (millis() - t1 < 10000) {
        Particle.process();
        delay(100);
    }
    Test::out->println("System reset timeout");
    return false;
}

int setKeyRotationTimeout(ctrl_request* req) {
    const auto data = JSONValue::parse(req->request_data, req->request_size);
    CHECK_TRUE(data.isObject(), SYSTEM_ERROR_BAD_DATA);
    bool cmd = false;
    int timeout = 0;
    JSONObjectIterator it(data);
    while (it.next()) {
        if (it.name() == "c") {
            cmd = it.value().toString() == "T";
        } else if (it.name() == "t") {
            timeout = it.value().toInt();
        }
    }
    CHECK_TRUE(cmd, SYSTEM_ERROR_NOT_SUPPORTED);
    CHECK_TRUE(timeout > 0, SYSTEM_ERROR_INVALID_ARGUMENT);
    keyRotationTotalTimeout = timeout;
    return 0;
}

} // namespace

int test_app_ctrl_request_handler(ctrl_request* req) {
    return setKeyRotationTimeout(req);
}

test(01_get_original_keys) {
    System.disableReset();
    assertTrue(saveOriginalKey());
    // Validate that the device can connect using the current key
    assertTrue(connect());
    assertTrue(pushKeys());
    assertTrue(disconnect());
}

test(02_wait_for_key_rotation) {
    assertTrue(waitForKeyRotation(keyRotationTotalTimeout));
}

test(03_wait_for_key_rotation_retry) {
    std::unique_ptr<char[]> origKey;
    assertTrue(loadOriginalKey(origKey));
    std::unique_ptr<char[]> curKey;
    assertTrue(readPrivateKey(curKey));
    if (std::memcmp(curKey.get(), origKey.get(), DCT_ALT_DEVICE_PRIVATE_KEY_SIZE) != 0) {
        return;
    }
    origKey.reset();
    curKey.reset();
    Test::out->println("Device key hasn't changed");
    assertTrue(waitForKeyRotation(KEY_ROTATION_RETRY_TIMEOUT));
}

test(04_get_new_keys) {
    System.disableReset();
    // Validate that the device can connect using the new key
    assertTrue(connect());
    assertTrue(pushKeys());
}

test(99_cleanup) {
    unlink(ORIGINAL_KEY_FILE);
    if (System.resetPending()) {
        expectSafeMode();
        System.enableReset();
        delay(10000);
        fail();
        return;
    }
    System.enableReset();
}
