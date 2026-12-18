const { OpenOcdFlashInterface } = require('@particle/device-os-flash-util/lib/openocd');
const { UsbFlashInterface } = require('@particle/device-os-flash-util/lib/usb');
const { Flasher } = require('@particle/device-os-flash-util/lib/flasher');
const { ModuleCache } = require('@particle/device-os-flash-util/lib/module');
const { Logger, LogLevel } = require('@particle/device-os-flash-util/lib/log');

const fs = require('fs');
const path = require('path');
const os = require('os');
const { setTimeout: delay } = require('node:timers/promises');

const DEFAULT_LOCAL_MODULE_CACHE_DIR = path.join(os.homedir(), '.particle', 'device-os-flash', 'binaries');
const DEFAULT_KNOWN_GOOD_RELEASE = '6.3.5';
const DEFAULT_FLASH_MAX_RETRIES = 99;
const DEFAULT_READY_TIMEOUT = 2 * 60 * 1000;
const READY_CHECK_INTERVAL = 2000;

// Pending ModuleCache.getReleaseModules() calls by release version
const pendingReleaseModules = new Map();

// Serial numbers of the debug adapters by device ID
const adapterSerials = new Map();

// Directory for cached module binaries
let cacheDir;

let logger;

function defaultLogger() {
	if (!logger) {
		logger = new Logger({ level: LogLevel.VERBOSE });
	}
	return logger;
}

function createTempDir() {
	const prefix = path.join(os.tmpdir(), 'device-os-integration-test-');
	return fs.mkdtempSync(prefix);
}

async function withTempDir(fn) {
	const tempDir = createTempDir();
	try {
		return await fn(tempDir);
	} finally {
		fs.rmSync(tempDir, { recursive: true, force: true });
	}
}

function getCacheDir() {
	// TODO: Share the cache directory between multiple test runner processes?
	if (!cacheDir) {
		const dir = createTempDir();
		const removeDir = () => {
			fs.rmSync(dir, { recursive: true, force: true });
		};
		process.on('exit', removeDir);
		// Adding a signal listener disables Node's default behavior of terminating the process, but
		// the test runner installs its own listeners and takes care of exiting the process properly
		process.on('SIGINT', removeDir);
		process.on('SIGTERM', removeDir);
		cacheDir = dir;
	}
	return cacheDir;
}

async function withModuleCache({ cacheDir = getCacheDir(), tempDir, log = defaultLogger() }, fn) {
	const cache = new ModuleCache({ cacheDir, tempDir, log });
	await cache.init();
	try {
		return await fn(cache);
	} finally {
		await cache.shutdown();
	}
}

async function getLocalReleaseModules(version, { tempDir, log = defaultLogger() }) {
	const cacheDir = process.env.DEVICE_OS_TEST_RUNNER_MODULE_CACHE_DIR || DEFAULT_LOCAL_MODULE_CACHE_DIR;
	const releaseDir = path.join(cacheDir, version);
	if (!fs.existsSync(releaseDir)) {
		return [];
	}
	// Load the modules directly from the release directory so that the shared cache is never modified
	return withModuleCache({ cacheDir, tempDir, log }, (cache) => cache.getModulesFromPath(releaseDir));
}

async function getReleaseModules(version, { tempDir, log = defaultLogger() }) {
	let modules = await getLocalReleaseModules(version, { tempDir, log });
	if (modules.length) {
		return modules;
	}
	let promise = pendingReleaseModules.get(version);
	if (!promise) {
		// ModuleCache updates the cache directory in a non-atomic manner so concurrent calls for the
		// same release share the same pending promise
		promise = withModuleCache({ tempDir, log }, (cache) => cache.getReleaseModules(version)).finally(() => {
			pendingReleaseModules.delete(version);
		});
		pendingReleaseModules.set(version, promise);
	}
	modules = await promise;
	return [...modules];
}

async function getModules(platformId, { version, path: modulePath, tempDir, log = defaultLogger() }) {
	if (!version && !modulePath) {
		throw new Error('Either a release version or a path to the modules must be specified');
	}
	let modules;
	if (version) {
		modules = await getReleaseModules(version, { tempDir, log });
	} else {
		modules = await withModuleCache({ tempDir, log }, cache => cache.getModulesFromPath(modulePath));
	}
	modules = modules.filter(m => m.platformId === platformId);
	if (!modules.length) {
		throw new Error(`No modules found for platform ID ${platformId} in ${version ? `release ${version}` : modulePath}`);
	}
	return modules;
}

function replaceModules(modules, newModules) {
	const result = [...modules];
	for (const newModule of newModules) {
		const i = result.findIndex(m => m.type === newModule.type);
		if (i >= 0) {
			result[i] = newModule;
		} else {
			result.push(newModule);
		}
	}
	return result;
}

async function findDebugAdapterSerial(deviceId, { log = defaultLogger() } = {}) {
	let serial = adapterSerials.get(deviceId);
	if (serial) {
		return serial;
	}

	serial = process.env.DEVICE_OS_TEST_RUNNER_ADAPTER_SERIAL;
	let adapterMapFile = process.env.DEVICE_OS_TEST_RUNNER_ADAPTER_MAP;
	if (!serial && adapterMapFile) {
		let adapterMap = fs.readFileSync(adapterMapFile, 'utf8');
		adapterMap = JSON.parse(adapterMap);
		serial = adapterMap[deviceId];
	}

	const openocd = new OpenOcdFlashInterface({ log });
	await openocd.init();
	try {
		const adapters = await openocd.listDevices();
		if (serial) {
			if (adapters.some(adapter => adapter.serialNumber === serial)) {
				adapterSerials.set(deviceId, serial);
				return serial;
			}
		} else {
			for (const adapter of adapters) {
				try {
					await adapter.open();
					if (adapter.id === deviceId) {
						adapterSerials.set(deviceId, adapter.serialNumber);
						return adapter.serialNumber;
					}
				} catch (_err) {
					// Skip adapters that fail to open
				} finally {
					await adapter.close();
				}
			}
		}
	} finally {
		await openocd.shutdown();
	}
	throw new Error(`Debugger for ${deviceId} not found`);
}

async function waitUntilReady(device, { timeout = DEFAULT_READY_TIMEOUT } = {}) {
	let usbDevice;
	const timeoutAt = Date.now() + timeout;
	for (;;) {
		try {
			usbDevice = await device.getUsbDevice();
			break;
		} catch (err) {
			if (Date.now() >= timeoutAt) {
				throw new Error(`Device ${device.id} is not ready after flashing: ${err.message}`);
			}
			await delay(READY_CHECK_INTERVAL);
		}
	}
	await usbDevice.close();
}

async function flashModules(device, modules, { adapterSerial, maxRetries = DEFAULT_FLASH_MAX_RETRIES, waitReady = true,
		readyTimeout = DEFAULT_READY_TIMEOUT, tempDir, log = defaultLogger() }) {
	if (!adapterSerial) {
		adapterSerial = await findDebugAdapterSerial(device.id, { log });
	}
	const openocd = new OpenOcdFlashInterface({ log });
	await openocd.init();
	const usbInterface = new UsbFlashInterface({ log });
	await usbInterface.init();
	try {
		const adapters = await openocd.listDevices();
		const adapter = adapters.find(adapter => adapter.serialNumber === adapterSerial);
		if (!adapter) {
			throw new Error(`Adapter with serial ${adapterSerial} not found`);
		}
		adapter.platformId = device.platform.id;
		// Prevent the adapter from reading the device ID when it's opened by the flasher. On rtl872x,
		// this resets the device and leaves OpenOCD in a state where it hangs while flashing
		adapter.id = device.id;
		try {
			const flasher = new Flasher({
				name: device.id,
				device: adapter,
				dfu: adapter,
				usb: usbInterface,
				tempDir,
				log
			});
			await flasher.run(modules, { maxRetries });
		} finally {
			await adapter.close();
		}
		// Reset the device using the debugger
		await adapter.open();
		try {
			await adapter.reset();
		} finally {
			await adapter.close();
		}
	} finally {
		await usbInterface.shutdown();
		await openocd.shutdown();
	}
	if (waitReady) {
		await waitUntilReady(device, { timeout: readyTimeout });
	}
}

async function flashFromSource(device, source, { app, adapterSerial, maxRetries = DEFAULT_FLASH_MAX_RETRIES,
		waitReady = true, readyTimeout = DEFAULT_READY_TIMEOUT, log = defaultLogger() } = {}) {
	await withTempDir(async (tempDir) => {
		const platformId = device.platform.id;
		let modules = await getModules(platformId, { ...source, tempDir, log });
		if (app !== undefined) {
			let appPath;
			if (typeof app === 'string') {
				appPath = app;
			} else if (Buffer.isBuffer(app)) {
				appPath = path.join(tempDir, 'app.bin');
				fs.writeFileSync(appPath, app);
			} else {
				throw new Error('Application binary must be a path or Buffer');
			}
			const appModuleArr = await getModules(platformId, { path: appPath, tempDir, log });
			modules = replaceModules(modules, appModuleArr);
		}
		await flashModules(device, modules, { adapterSerial, maxRetries, waitReady, readyTimeout, tempDir, log });
	});
}

/**
 * Flash a Device OS release to a device using its debug adapter.
 *
 * The adapter is determined as follows:
 *
 * - `DEVICE_OS_TEST_RUNNER_ADAPTER_SERIAL`: serial number of the adapter;
 * - `DEVICE_OS_TEST_RUNNER_ADAPTER_MAP`: path to a JSON file mapping device IDs to serial numbers;
 * - otherwise, all connected adapters are probed to find the one connected to the device.
 *
 * @param {object} device Device.
 * @param {object} opts Options.
 * @param {string} opts.version Release version. The release is loaded from the module cache
 *        directory specified by the `DEVICE_OS_TEST_RUNNER_MODULE_CACHE_DIR` environment variable
 *        if it's there, otherwise it's downloaded from GitHub.
 * @param {string|Buffer} [opts.app] Application module binary to flash: a path to the binary or its
 *        contents. If not specified, the Tinker application included in the release is flashed.
 * @param {string} [opts.adapterSerial] Serial number of the debug adapter. Determined automatically
 *        if not specified.
 * @param {number} [opts.maxRetries] Maximum number of times flashing is retried after an error.
 * @param {boolean} [opts.waitReady] Wait until the device can be opened via USB after flashing.
 * @param {number} [opts.readyTimeout] Timeout for `opts.waitReady` in milliseconds.
 * @param {Logger} [opts.log] Logger.
 */
async function flashDeviceOs(device, { version, ...opts } = {}) {
	if (!version) {
		throw new Error('Release version is not specified');
	}
	await flashFromSource(device, { version }, opts);
}

/**
 * Flash the known good Device OS release to a device using its debug adapter.
 *
 * The release version can be overridden with the `DEVICE_OS_TEST_RUNNER_KNOWN_GOOD_RELEASE`
 * environment variable.
 *
 * See `flashDeviceOs()` for how the debug adapter connected to the device is determined.
 *
 * @param {object} device Device.
 * @param {object} [opts] Options (see `flashDeviceOs()`).
 */
async function flashKnownGoodDeviceOs(device, opts = {}) {
	const version = process.env.DEVICE_OS_TEST_RUNNER_KNOWN_GOOD_RELEASE || DEFAULT_KNOWN_GOOD_RELEASE;
	await flashDeviceOs(device, { ...opts, version });
}

/**
 * Flash the Device OS release that is being tested to a device using its debug adapter.
 *
 * The modules are loaded from the path specified by the `DEVICE_OS_TEST_RUNNER_RELEASE` environment
 * variable. Unless `opts.app` is specified, the test application currently used for the device is
 * flashed as well.
 *
 * See `flashDeviceOs()` for how the debug adapter connected to the device is determined.
 *
 * @param {object} device Device.
 * @param {object} [opts] Options (see `flashDeviceOs()`).
 */
async function flashTestDeviceOs(device, { app, ...opts } = {}) {
	if (!app) {
		app = device.testAppBinFile;
		if (!app) {
			throw new Error('Path to application binary is missing');
		}
	}
	const releasePath = process.env.DEVICE_OS_TEST_RUNNER_RELEASE;
	if (!releasePath) {
		throw new Error('DEVICE_OS_TEST_RUNNER_RELEASE is not set');
	}
	await flashFromSource(device, { path: releasePath }, { ...opts, app });
}

/**
 * Check that a device can be flashed using the functions provided by this module.
 *
 * Throws an error if any of the following conditions is not met:
 *
 * - `DEVICE_OS_TEST_RUNNER_RELEASE` is set to a path that exists;
 * - the path to the test application binary is known for the device;
 * - a debug adapter connected to the device is found (see `flashDeviceOs()`).
 *
 * @param {object} device Device.
 * @param {object} [opts] Options.
 * @param {Logger} [opts.log] Logger.
 */
async function checkCanFlash(device, opts = {}) {
	const releasePath = process.env.DEVICE_OS_TEST_RUNNER_RELEASE;
	if (!releasePath) {
		throw new Error('DEVICE_OS_TEST_RUNNER_RELEASE is not set');
	}
	if (!fs.existsSync(releasePath)) {
		throw new Error(`Release under test not found: ${releasePath}`);
	}
	if (!device.testAppBinFile) {
		throw new Error('Path to test application binary is missing');
	}
	await findDebugAdapterSerial(device.id, opts);
}

module.exports = {
	flashDeviceOs,
	flashKnownGoodDeviceOs,
	flashTestDeviceOs,
	checkCanFlash
};
