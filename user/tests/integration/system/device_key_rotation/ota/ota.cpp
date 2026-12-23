#include <memory>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

#include "application.h"

#include "dct.h"
#include "str_util.h"
#include "scope_guard.h"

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

// File for storing the original private key
const auto ORIGINAL_KEY_FILE = "/usr/test_device_key_rotation_key";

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

bool connect() {
    Particle.connect();
    return waitFor(Particle.connected, CONNECT_TIMEOUT);
}

bool disconnect() {
    Particle.disconnect();
    return waitFor(Particle.disconnected, DISCONNECT_TIMEOUT);
}

} // namespace

test(01_get_original_keys) {
    assertTrue(saveOriginalKey());
    assertTrue(pushKeys());
}

test(02_update_device_os) {
    // The device firmware is updated by the JS part of the test
}

test(03_wait_for_key_rotation) {
    // The device may have received the key change request while it was in safe mode getting the
    // system update, in which case the key has been changed already
    std::unique_ptr<char[]> origKey;
    assertTrue(loadOriginalKey(origKey));
    std::unique_ptr<char[]> curKey;
    assertTrue(readPrivateKey(curKey));
    if (std::memcmp(curKey.get(), origKey.get(), DCT_ALT_DEVICE_PRIVATE_KEY_SIZE) != 0) {
        Test::out->println("Device key has been changed already");
        return;
    }
    origKey.reset();
    curKey.reset();

    System.disableReset();
    // The key rotation can only start when the device connects to the cloud. Reconnect until the
    // rotation results in a pending reset
    Test::out->println("Waiting for the key rotation to start");
    bool pending = false;
    auto t1 = millis();
    while (millis() - t1 < KEY_ROTATION_TOTAL_TIMEOUT) {
        if (connect() && waitFor(System.resetPending, KEY_ROTATION_ATTEMPT_TIMEOUT)) {
            pending = true;
            break;
        }
        disconnect();
    }
    if (!pending) {
        System.enableReset();
        Test::out->println("Key rotation timeout");
        fail();
        return;
    }
    // The device will reset into safe mode to validate the new key and then reset back into normal
    // mode once the key is accepted
    expectSafeMode();
    System.enableReset();
    t1 = millis();
    while (millis() - t1 < 10000) {
        Particle.process();
        delay(100);
    }
    Test::out->println("System reset timeout");
    fail();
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
