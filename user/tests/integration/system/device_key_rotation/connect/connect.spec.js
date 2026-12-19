/*
 * Device key rotation test.
 *
 * The device reconnects to the cloud until it receives a key change request, and then resets to
 * validate the new key. The test checks that the device can connect using the new key and that the
 * new key differs from the original one.
 *
 * There's no public cloud API for starting the key rotation for a device, so this test needs to be
 * run manually and is skipped by default.
 *
 * To run the test, set the `DEVICE_KEY_ROTATION_TEST` environment variable to 1. When the test
 * prints a message asking to start the key rotation, start it for the device in the cloud.
 */
suite('Device key rotation');

platform('gen3', 'gen4');
systemThread('enabled');

timeout(30 * 60 * 1000); // See KEY_ROTATION_TOTAL_TIMEOUT in connect.cpp

const { getKeys, validateKeys } = require('../common');
const { isEnvFlagSet } = require('../../../test/env');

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
	console.log(`
**************************************************************
Start the key rotation for device ${device.id} now
**************************************************************
`);
});

test('02_wait_for_key_rotation', async function() {
});

test('03_get_new_keys', async function() {
	const [privKey, pubKey] = getKeys(device);
	expect(privKey).to.not.deep.equal(origPrivKey);
	validateKeys(privKey, pubKey);
});
