suite('00_before: Preparation/Setup for HIL Testing');

platform('gen3', 'gen4');
systemThread('enabled');

const { unsetDeviceVariables, unsetProductVariables } = require('../test/env');
const Particle = require('particle-api-js');

const { waitFlashStatusEvent, flash } = require('../test/ota');
const { post } = require('../test/api');
const { readFile } = require('fs').promises;
const { createPublicKey } = require('crypto');

const TEST_REQUEST_TYPE = 10; // CTRL_REQUEST_APP_CUSTOM

const SERVER_KEY_SIZE = 192; // DCT_ALT_SERVER_PUBLIC_KEY_SIZE
const SERVER_ADDRESS_SIZE = 128; // DCT_ALT_SERVER_ADDRESS_SIZE
const SERVER_DOMAIN_MAX_LENGTH = 63; // sizeof(ServerAddress::domain) - 1
const DOMAIN_NAME = 1;

let device;
let deviceId;
let api;

function devicePublicKeyPem(hex) {
    const der = Buffer.from(hex.replace(/^(00)+/, ''), 'hex');
    return createPublicKey({ key: der, format: 'der', type: 'spki' }).export({ format: 'pem', type: 'spki' });
}

async function targetServerKey() {
    const url = process.env.DEVICE_OS_TEST_SERVER_KEY_URL;
    if (!url) {
        return null;
    }
    const resp = await fetch(url);
    if (!resp.ok) {
        throw new Error(`Failed to download the server key from ${url}: ${resp.status}`);
    }
    const blob = Buffer.from(await resp.arrayBuffer());
    if (blob.length !== SERVER_KEY_SIZE + SERVER_ADDRESS_SIZE) {
        throw new Error(`Unexpected server key size: ${blob.length}`);
    }
    createPublicKey({ key: blob.subarray(0, derLength(blob)), format: 'der', type: 'spki' });
    const hostname = process.env.DEVICE_OS_TEST_SERVER_HOSTNAME;
    if (hostname) {
        blob.set(serverAddress(hostname), SERVER_KEY_SIZE);
    }
    return blob;
}

function serverAddress(hostname) {
    const name = Buffer.from(hostname, 'ascii');
    if (!name.length || name.length > SERVER_DOMAIN_MAX_LENGTH || !/^[\x21-\x7e]+$/.test(hostname)) {
        throw new Error(`Invalid server hostname: ${hostname}`);
    }
    const addr = Buffer.alloc(SERVER_ADDRESS_SIZE, 0xff);
    addr[0] = DOMAIN_NAME;
    addr[1] = name.length;
    name.copy(addr, 2);
    return addr;
}

function derLength(buf) {
    expect(buf[0]).to.equal(0x30); // SEQUENCE
    let len = buf[1];
    let hdrLen = 2;
    if (len & 0x80) {
        const lenBytes = len & 0x7f;
        len = buf.readUIntBE(hdrLen, lenBytes);
        hdrLen += lenBytes;
    }
    return hdrLen + len;
}

async function sendServerKeyRequest(req) {
    const usbDev = await device.getUsbDevice();
    const rep = await usbDev.sendControlRequest(TEST_REQUEST_TYPE, Buffer.from(JSON.stringify(req)));
    expect(rep.result).to.equal(0);
    return rep.data;
}

before(function() {
    api = new Particle({
        baseUrl: this.particle.apiClient.instance.baseUrl, // TODO: Expose as an ApiClient property
        auth: this.particle.apiClient.token
    });

    device = this.particle.devices[0];
    deviceId = device.id;
    device.on('mailbox', (msg) => {
        console.log('mailbox msg', msg);
    });
});

after(function() {
    device.removeAllListeners('mailbox');
});

test('00_restore_and_backup_wifi_config', async function () {

});

test('01_remove_static_ip', async function () {

});

test('01a_sync_device_public_key', async function () {
    const key = {
        deviceID: deviceId,
        publicKey: devicePublicKeyPem(device.mailBox.pop().d),
        algorithm: 'ecc',
        filename: 'device-os-test',
        order: `manual_${Date.now()}`
    };
    try {
        try {
            await post(api, `/v1/provisioning/${deviceId}`, key);
        } catch (err) {
            if (err.statusCode !== 400) {
                throw err;
            }
            console.log(`Provisioning ${deviceId} as a new ${device.platform.name} device: ${err.body && err.body.error}`);
            await post(api, `/v1/provisioning/${deviceId}`, { ...key, product_id: device.platform.id });
        }
    } catch (err) {
        console.log(`Failed to provision device public key: ${err.statusCode || ''} ${(err.body && err.body.error) || err.shortErrorDescription || err.message}`);
    }
});

test('01b_select_server', async function () {
    const target = await targetServerKey();
    if (!target) {
        return;
    }
    const current = await sendServerKeyRequest({ c: 'K' });
    if (target.equals(current)) {
        return;
    }
    const hostname = process.env.DEVICE_OS_TEST_SERVER_HOSTNAME;
    console.log(`Switching the server key to ${process.env.DEVICE_OS_TEST_SERVER_KEY_URL}${hostname ? ` with hostname ${hostname}` : ''}`);
    await sendServerKeyRequest({ c: 'k', d: target.toString('hex') });
});

test('01c_connect_to_selected_server', async function () {
});

test('02_clear_env', async function () {
    await unsetProductVariables(api, deviceId);
    await unsetDeviceVariables(api, deviceId);
});

test('03_restore_cloud_after_env_clear', async function () {

});

test('04_ota_self_flash_start', async function () {
    this.timeout(10 * 60 * 1000);
    const appData = await readFile(device.testAppBinFile);
    // Reset device-service OTA flash attempt count by OTA flashing the current app test binary.
    // This should ensure that subsequent OTA downloads (like repeated empty env var asset OTAs) 
    // should succeed for the duration of the test runner suites as long as we do not exceed the
    // device service maxSameBinaryAttempts threshold (defaults to 30).
    await flash(this, appData, { filename: '00_before.bin' });
});

test('05_ota_self_flash_finalize', async function () {

});

test('06_erase_factory_module', async function () {

});

test('07_enable_listening_mode', async function () {

});

test('08_disable_external_rtc', async function() {

});

test('09_verify_external_rtc_default_state', async function() {

});

test('10_report_muon_presence', async function() {
    const msg = device.mailBox.pop();
    console.log(`Muon detected: ${msg.d === 'muon=true' ? 'yes' : 'no'}`);
});

test('11_configure_muon_board_and_exrtc', async function() {

});

test('12_verify_muon_exrtc_configuration', async function() {

});

after(function() {
    // console.log('after js runs');
});
