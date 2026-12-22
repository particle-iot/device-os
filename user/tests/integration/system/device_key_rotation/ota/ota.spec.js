/*
 * Device key rotation test with an OTA system update.
 *
 * The test downgrades the device to the known good Device OS release using the debug adapter and
 * then updates to the release under test OTA. Once the device is connected to the cloud running
 * that release, it receives the key change request.
 *
 * There's no public cloud API for starting the key rotation for a device, so this test needs to be
 * run manually and is skipped by default.
 *
 * To run the test, set the `DEVICE_KEY_ROTATION_TEST` environment variable to 1. When the test
 * prints a message asking to start the key rotation, start it for the device in the cloud.
 *
 * If the test fails before the device gets the system update, the release under test is restored
 * using the debug adapter. The release is loaded from the path specified by the
 * `DEVICE_OS_TEST_RUNNER_RELEASE` environment variable, which needs to be set.
 *
 * See `test/flash.js` for how the debug adapter connected to the device is determined.
 */
suite('Device key rotation with OTA system update');

platform('gen3', 'gen4');
systemThread('enabled');

timeout(30 * 60 * 1000); // See KEY_ROTATION_TOTAL_TIMEOUT in ota.cpp

const { getKeys, validateKeys } = require('../common');
const { flashKnownGoodDeviceOs, flashTestDeviceOs, checkCanFlash } = require('../../../test/flash');
const { isEnvFlagSet } = require('../../../test/env');

const { setTimeout: delay } = require('node:timers/promises');

// How long to wait for the device to get the system update and start running the test application
const OTA_UPDATE_TIMEOUT = 20 * 60 * 1000;

// Interval at which the device is checked for running the test application
const TEST_APP_CHECK_INTERVAL = 5000;

let origPrivKey;
let device;

// Whether the device needs to be flashed with the release under test when the test completes
let needRestore = false;

// Waits until the device is running the test application
async function waitForTestApp(device, { timeout }) {
	const timeoutAt = Date.now() + timeout;
	for (;;) {
		try {
			// This request is only supported by the test application
			await device.getTests();
			return;
		} catch (err) {
			if (Date.now() >= timeoutAt) {
				throw new Error(`Device is not running the test application: ${err.message}`);
			}
		}
		await delay(TEST_APP_CHECK_INTERVAL);
	}
}

before(async function() {
	if (!isEnvFlagSet('DEVICE_KEY_ROTATION_TEST')) {
		this.skip();
		return;
	}
	device = this.particle.devices[0];
	await checkCanFlash(device);
});

after(async function() {
	if (needRestore) {
		console.log('Restoring the release under test');
		await flashTestDeviceOs(device);
		needRestore = false;
	}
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
	const delayMs = 60 * 1000;
	console.log(`The test will continue in ${delayMs / 1000}s`);
	await delay(delayMs);
});

test('02_update_device_os', async function() {
	// Flash the known good Device OS with the test application. The application requires a newer
	// Device OS version so the device will boot into safe mode and get a system update OTA
	needRestore = true;
	await flashKnownGoodDeviceOs(device, { app: device.testAppBinFile });

	console.log('Waiting for the device to get the system update OTA');
	await waitForTestApp(device, { timeout: OTA_UPDATE_TIMEOUT });
	// The device is running the release under test now
	needRestore = false;
});

test('03_wait_for_key_rotation', async function() {
});

test('04_get_new_keys', async function() {
	const [privKey, pubKey] = getKeys(device);
	expect(privKey).to.not.deep.equal(origPrivKey);
	validateKeys(privKey, pubKey);
});
