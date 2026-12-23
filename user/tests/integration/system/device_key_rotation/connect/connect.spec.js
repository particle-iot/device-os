/*
 * Device key rotation test.
 *
 * The device reconnects to the cloud until it receives a key change request, and then resets to
 * validate the new key. If the new key isn't accepted, the device waits for another key change
 * request. The test checks that the device can connect using the new key and that the new key differs
 * from the original one.
 *
 * There's no public cloud API for starting the key rotation for a device, so this test needs to be
 * run manually and is skipped by default.
 *
 * To run the test, set the `DEVICE_KEY_ROTATION_TEST` environment variable to 1. When the test
 * prints a message asking to start the key rotation, start it for the device in the cloud.
 *
 * `DEVICE_KEY_ROTATION_TIMEOUT` sets how long to wait for the key rotation, in minutes (default: 30).
 */
suite('Device key rotation');

platform('gen3', 'gen4');
systemThread('enabled');

const { getKeys, validateKeys } = require('../common');
const { isEnvFlagSet } = require('../../../test/env');

const TEST_REQUEST_TYPE = 10; // CTRL_REQUEST_APP_CUSTOM

const rotationTimeout = (Number(process.env.DEVICE_KEY_ROTATION_TIMEOUT) || 30) * 60 * 1000;

timeout(rotationTimeout + 5 * 60 * 1000);

let origPrivKey;
let device;

before(function() {
	if (!isEnvFlagSet('DEVICE_KEY_ROTATION_TEST')) {
		this.skip();
		return;
	}
	device = this.particle.devices[0];
});

test('01_get_original_keys', async function() {
	const [privKey, pubKey] = getKeys(device);
	validateKeys(privKey, pubKey);
	origPrivKey = privKey;
	const usbDev = await device.getUsbDevice();
	const rep = await usbDev.sendControlRequest(TEST_REQUEST_TYPE, Buffer.from(JSON.stringify({ c: 'T', t: rotationTimeout })));
	expect(rep.result).to.equal(0);
	console.log(`
**************************************************************
Start the key rotation for device ${device.id} (${device.name || device.platform.name}) now
Waiting up to ${rotationTimeout / 60000} minutes
**************************************************************
`);
});

test('02_wait_for_key_rotation', async function() {
});

test('03_wait_for_key_rotation_retry', async function() {
});

test('04_get_new_keys', async function() {
	const [privKey, pubKey] = getKeys(device);
	expect(privKey).to.not.deep.equal(origPrivKey);
	validateKeys(privKey, pubKey);
});

test('99_cleanup', async function() {
});
