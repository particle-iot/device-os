/**
 ******************************************************************************
  Copyright (c) 2015 Particle Industries, Inc.  All rights reserved.

  This library is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation, either
  version 3 of the License, or (at your option) any later version.

  This library is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, see <http://www.gnu.org/licenses/>.
 ******************************************************************************
 */

#include "application.h"
#include "unit-test/unit-test.h"
#include "scope_guard.h"
#include <algorithm>
#include <atomic>

#if Wiring_WiFi == 1

#if !HAL_PLATFORM_WIFI_SCAN_ONLY

const auto MAX_RETRIES_RESOLVE_TESTS = 5;

test(WIFI_00_connect)
{
    WiFi.on();
    WiFi.connect();
    Particle.connect();
    assertTrue(waitFor(WiFi.ready, HAL_PLATFORM_MAX_CLOUD_CONNECT_TIME));
    assertTrue(waitFor(Particle.connected, HAL_PLATFORM_MAX_CLOUD_CONNECT_TIME));
}

test(WIFI_01_resolve_3_levels)
{
    IPAddress address = {};
    for (int i=0; i<MAX_RETRIES_RESOLVE_TESTS && !address.version(); i++) {
        // Break out of the loop if address.version() is not 0,
        // as a valid address has a non-zero version() value
        address = WiFi.resolve("pool.ntp.org");
    }
    assertNotEqual(address.version(), 0);
    assertNotEqual(address, 0);
    IPAddress compare = IPAddress(address[0], address[1], address[2], address[3]);
    assertTrue(compare==address);
}

test(WIFI_02_resolve_4_levels)
{
    IPAddress address = {};
    for (int i=0; i<MAX_RETRIES_RESOLVE_TESTS && !address.version(); i++) {
        // Break out of the loop if address.version() is not 0,
        // as a valid address has a non-zero version() value
        address = WiFi.resolve("north-america.pool.ntp.org");
    }
    assertNotEqual(address.version(), 0);
    assertNotEqual(address, 0);
}

test(WIFI_03_resolve) {
    IPAddress addr = WiFi.resolve("this.is.not.a.real.host");
    assertEqual(addr, 0);
}

test(WIFI_04_ping) {
    assertTrue(WiFi.ready());
    IPAddress addr;
    for (int i = 0; i < 5; i++) {
        addr = WiFi.resolve("dns.google");
        if (addr) {
            break;
        }
    }
    assertTrue((bool)addr);
    assertMoreOrEqual(WiFi.ping(addr, 5), 2);
    assertMoreOrEqual(WiFi.ping("dns.google", 5), 2);
}

namespace {
void checkIPAddress(const char* name, const IPAddress& address)
{
    if (address.version()==0 || !address)
    {
        Serial.print("address failed:");
        Serial.println(name);
        assertNotEqual(address.version(), 0);
        assertNotEqual(address, 0);
    }
}
} // anonymous

void checkEtherAddress(const uint8_t* address)
{
    uint8_t sum = 0;
    for (int i=0; i<6; i++)
    {
        sum |= address[i];
    }
    assertNotEqual(sum, 0);
}

test(WIFI_05_config)
{
    checkIPAddress("local", WiFi.localIP());
    checkIPAddress("gateway", WiFi.gatewayIP());

    uint8_t ether[6];
    uint8_t ether2[6];
    memset(ether, 0, 6);
    memset(ether2, 0, 6);

    assertTrue(WiFi.macAddress(ether)==ether);
    assertTrue(WiFi.macAddress(ether2)==ether2);
    checkEtherAddress(ether);
    assertTrue(!memcmp(ether, ether2, 6))

    memset(ether, 0, 6);
    memset(ether2, 0, 6);
    assertTrue(WiFi.BSSID(ether)==ether);
    assertTrue(WiFi.BSSID(ether2)==ether2);
    checkEtherAddress(ether);
    assertTrue(!memcmp(ether, ether2, 6));

    checkIPAddress("dnsServer", WiFi.dnsServerIP());
    checkIPAddress("dhcpServer", WiFi.dhcpServerIP());
}

#endif // !HAL_PLATFORM_WIFI_SCAN_ONLY

test(WIFI_06_scan)
{
    if (!WiFi.isOn()) {
        WiFi.on();
        assertTrue(waitFor(WiFi.isOn, 30000));
    }
    spark::Vector<WiFiAccessPoint> aps(20);
    int apsFound = WiFi.scan(aps.data(), 20);
    assertMoreOrEqual(apsFound, 1);
}

#if !HAL_PLATFORM_WIFI_SCAN_ONLY

test(WIFI_07_restore_connection)
{
    set_system_mode(AUTOMATIC);
    if (!Particle.connected())
    {
        Particle.connect();
    }
}

#endif // !HAL_PLATFORM_WIFI_SCAN_ONLY

#if !HAL_PLATFORM_NCP
test(WIFI_08_reset_hostname)
{
    assertEqual(WiFi.setHostname(NULL), 0);
}

test(WIFI_09_default_hostname_equals_device_id)
{
    String hostname = WiFi.hostname();
    String devId = System.deviceID();
    assertEqual(hostname, devId);
}

test(WIFI_10_custom_hostname_can_be_set)
{
    String hostname("testhostname");
    assertEqual(WiFi.setHostname(hostname), 0);
    assertEqual(WiFi.hostname(), hostname);
}

test(WIFI_11_restore_default_hostname)
{
    assertEqual(WiFi.setHostname(NULL), 0);
}
#endif //!HAL_PLATFORM_NCP

test(WIFI_12_scan_returns_zero_result_or_error_when_wifi_is_off)
{
    WiFiAccessPoint results[5];
    WiFi.off();
    uint32_t ms = millis();
    while (WiFi.ready()) {
        if (millis() - ms >= 10000) {
            assertTrue(false);
        }
    }
    // Delay a bit here just in case
    delay(5000);
    assertLessOrEqual(WiFi.scan(results, 5), 0);
}

#if !HAL_PLATFORM_WIFI_SCAN_ONLY

test(WIFI_13_restore_connection)
{
    if (!Particle.connected())
    {
        Particle.connect();
    }
}

test(WIFI_14_wifi_class_methods_work_correctly_when_wifi_interface_is_off) {
    Particle.disconnect();
    WiFi.disconnect();
    WiFi.off();
    delay(1000);
    SCOPE_GUARD({
        // Restore the connection
        WiFi.on();
        WiFi.connect();
        Particle.connect();
    });
    waitForNot(WiFi.ready, 30000);
    assertEqual(WiFi.ready(), false);

    uint8_t tmp[6];

    // These methods should still work correctly while the WiFi interface
    // is turned off

    // Don't care about the result. Some platforms
    // might be able to provide the MAC with WiFi interface off,
    // some might not.
    (void)WiFi.macAddress(tmp);

    // The rest of the functions use this method and some of them
    // don't have nullptr checks.
    auto conf = WiFi.wifi_config();
    assertFalse(conf == nullptr);

    // All these should be 0.0.0.0
    IPAddress zeroAddr;
    assertEqual(WiFi.localIP(), zeroAddr);
    assertEqual(WiFi.subnetMask(), zeroAddr);
    assertEqual(WiFi.gatewayIP(), zeroAddr);
    assertEqual(WiFi.dnsServerIP(), zeroAddr);
    assertEqual(WiFi.dhcpServerIP(), zeroAddr);
    auto sig = WiFi.RSSI();
    assertEqual(sig.getQuality(), -1.0f);
    assertEqual(sig.getQualityValue(), 0.0f);
    assertEqual(sig.getStrength(), -1.0f);
    assertEqual(sig.getStrengthValue(), 0.0f);
    assertNotEqual(WiFi.getAntenna(), ANT_NONE);
    auto ssid = WiFi.SSID();
    if (ssid) {
        assertEqual(strlen(WiFi.SSID()), 0);
    }
    // 00:00:00:00:00:00 or ff:ff:ff:ff:ff:ff
    auto bssid = WiFi.BSSID(tmp);
    const uint8_t bssidRef[6] = {};
    const uint8_t bssidRefFf[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    assertTrue(!memcmp(bssidRef, bssid, sizeof(bssidRef)) || !memcmp(bssidRefFf, bssid, sizeof(bssidRefFf)));
}

namespace {

const unsigned RADIO_OFF_ON_CYCLES = 3;
const unsigned BLE_OFF_ON_CYCLES = 10;
const system_tick_t WIFI_OFF_TIMEOUT = 30000;
const system_tick_t BLE_OFF_RELEASING_RADIO_MAX_US = 270000;
const unsigned BLE_OFF_ON_CYCLES_WIFI_CONNECTED = 3;
const uint16_t BLE_SCAN_INTERVAL = 800; // 500 ms in units of 0.625 ms
const uint16_t BLE_SCAN_TIMEOUT = 0; // indefinite
const system_tick_t BLE_SCAN_START_DELAY = 1000;
const system_tick_t BLE_SCAN_STOP_POLL_INTERVAL = 10;
const unsigned PINGS_DURING_BLE_SCAN = 20;
const system_tick_t PING_TIMEOUT = 1000;

} // anonymous

test(WIFI_15_wifi_connects_after_radio_is_fully_turned_off) {
    SCOPE_GUARD({
#if HAL_PLATFORM_BLE
        BLE.on();
#endif // HAL_PLATFORM_BLE
        WiFi.on();
        WiFi.connect();
        Particle.connect();
    });
    for (unsigned i = 0; i < RADIO_OFF_ON_CYCLES; i++) {
        Particle.disconnect();
        WiFi.disconnect();
        WiFi.off();
#if HAL_PLATFORM_BLE
        assertEqual(BLE.off(), (int)SYSTEM_ERROR_NONE);
#endif // HAL_PLATFORM_BLE
        assertTrue(waitFor(WiFi.isOff, WIFI_OFF_TIMEOUT));

        WiFi.on();
        WiFi.connect();
        Particle.connect();
        assertTrue(waitFor(WiFi.ready, HAL_PLATFORM_MAX_CLOUD_CONNECT_TIME));
        assertTrue(waitFor(Particle.connected, HAL_PLATFORM_MAX_CLOUD_CONNECT_TIME));
#if HAL_PLATFORM_BLE
        assertEqual(BLE.on(), (int)SYSTEM_ERROR_NONE);
#endif // HAL_PLATFORM_BLE
    }
}

#if HAL_PLATFORM_BLE
test(WIFI_16_ble_off_releasing_radio_completes_in_time) {
    SCOPE_GUARD({
        BLE.stopAdvertising();
        BLE.on();
        WiFi.on();
        WiFi.connect();
        Particle.connect();
    });
    Particle.disconnect();
    WiFi.disconnect();
    WiFi.off();
    assertTrue(waitFor(WiFi.isOff, WIFI_OFF_TIMEOUT));
    system_tick_t offUs[BLE_OFF_ON_CYCLES] = {};
    for (unsigned i = 0; i < BLE_OFF_ON_CYCLES; i++) {
        auto start = micros();
        int r = BLE.off();
        offUs[i] = micros() - start;
        assertEqual(r, (int)SYSTEM_ERROR_NONE);
        assertEqual(BLE.on(), (int)SYSTEM_ERROR_NONE);
    }
    assertEqual(BLE.advertise(), (int)SYSTEM_ERROR_NONE);
    assertTrue(BLE.advertising());
    assertEqual(BLE.stopAdvertising(), (int)SYSTEM_ERROR_NONE);
#if HAL_PLATFORM_RTL872X
    std::sort(offUs, offUs + BLE_OFF_ON_CYCLES);
    assertLess(offUs[BLE_OFF_ON_CYCLES / 2], BLE_OFF_RELEASING_RADIO_MAX_US);
#endif // HAL_PLATFORM_RTL872X
}

test(WIFI_17_wifi_receives_data_during_ble_scan_after_ble_is_turned_off_and_on) {
    WiFi.on();
    WiFi.connect();
    assertTrue(waitFor(WiFi.ready, HAL_PLATFORM_MAX_CLOUD_CONNECT_TIME));
    IPAddress addr;
    for (int i = 0; i < MAX_RETRIES_RESOLVE_TESTS && !addr; i++) {
        addr = WiFi.resolve("dns.google");
    }
    assertTrue((bool)addr);

    // WiFi stays connected
    for (unsigned i = 0; i < BLE_OFF_ON_CYCLES_WIFI_CONNECTED; i++) {
        assertEqual(BLE.off(), (int)SYSTEM_ERROR_NONE);
        assertEqual(BLE.on(), (int)SYSTEM_ERROR_NONE);
    }
    assertTrue(WiFi.ready());

    BleScanParams origParams = {};
    origParams.size = sizeof(origParams);
    origParams.version = BLE_API_VERSION;
    assertEqual(BLE.getScanParameters(origParams), (int)SYSTEM_ERROR_NONE);
    auto params = origParams;
    params.interval = BLE_SCAN_INTERVAL;
    params.window = BLE_SCAN_INTERVAL; // The radio is never idle between the scan windows
    params.timeout = BLE_SCAN_TIMEOUT;
    assertEqual(BLE.setScanParameters(params), (int)SYSTEM_ERROR_NONE);

    std::atomic<bool> scanDone(false);
    int scanResult = 0;
    Thread scanThread("ble_scan", [&]() {
        scanResult = BLE.scan([](const BleScanResult* result, void* context) {}, nullptr);
        scanDone = true;
    });
    delay(BLE_SCAN_START_DELAY);
    const bool scanning = BLE.scanning();
    const int replies = WiFi.ping(addr, PINGS_DURING_BLE_SCAN, PING_TIMEOUT);
    const bool stillScanning = !scanDone;
    while (!scanDone) {
        BLE.stopScanning();
        delay(BLE_SCAN_STOP_POLL_INTERVAL);
    }
    scanThread.join();
    BLE.setScanParameters(origParams);

    assertTrue(scanning);
    assertTrue(stillScanning);
    assertMoreOrEqual(scanResult, 0);
    assertMoreOrEqual(replies, (int)PINGS_DURING_BLE_SCAN / 2);
}
#endif // HAL_PLATFORM_BLE

#endif // !HAL_PLATFORM_WIFI_SCAN_ONLY

#endif
