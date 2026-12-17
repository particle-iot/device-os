suite('Manufacturing: empty external flash');

platform('gen3', 'gen4');
systemThread('enabled');

const usb = require('particle-usb');
const { platforms } = require('@particle/device-constants');
const { findDebugAdapterSerial, flashDeviceOs, flashKnownGoodDeviceOs, flashTestDeviceOs } = require('../../test/flash');

const { setTimeout: delay } = require('node:timers/promises');

let device = null;

let dumps = null;

let deviceOnline = false;

let currentDeviceOsVersion = null;

let adapterSerial = null;

async function openWithRetry(deviceId, opts) {
    let err = null;
    for (let i = 0; i < 20; i++) {
        try {
            const device = await usb.openDeviceById(deviceId, opts);
            return device;
        } catch (e) {
            console.log(e);
            err = e;
        }
        await delay(i * 1000);
    }
    if (err) {
        throw err;
    }
}

before(async function() {
    device = this.particle.devices[0];
    device.on('mailbox', (msg) => {
        console.log('mailbox msg', msg);
    });

    // Make sure the device can be recovered via the debugger before erasing its flash
    adapterSerial = await findDebugAdapterSerial(device.id);
});

after(function() {
    device.removeAllListeners('mailbox');
});

function getFlashInfo(platformId, type) {
    for (const [, plat] of Object.entries(platforms)) {
        if (plat.id === platformId && plat.dfu && plat.dfu.storage) {
            const extFlash = plat.dfu.storage.find(s => s.type === type);
            if (extFlash) {
                return { altSetting: extFlash.alt, platform: plat };
            }
        }
    }
    return null;
}

async function getDfuSegments(dfu, altSetting) {
    await dfu.setAltSetting(altSetting);
    return dfu._memoryInfo.segments;
}

test('01_backup_external_flash_and_erase', async function() {
    const deviceId = device.id;
    const platformId = device.platform.id;

    // Capture current Device OS version before entering DFU mode
    if (!currentDeviceOsVersion) {
        const usbDevice = await device.getUsbDevice();
        currentDeviceOsVersion = usbDevice.firmwareVersion;
        await usbDevice.close();
        console.log(`Device OS version: ${currentDeviceOsVersion}`);
    }

    const extFlashInfo = getFlashInfo(platformId, 'externalFlash');
    const intFlashInfo = getFlashInfo(platformId, 'internalFlash');

    let dfuDevice = null;
    try {
        // Enter DFU mode via particle-usb
        const usbDevice = await device.getUsbDevice();
        await usbDevice.enterDfuMode();
        await usbDevice.close();

        dfuDevice = await openWithRetry(deviceId, { includeDfu: true });

        if (extFlashInfo) {
            // Discover external flash region from DFU memory descriptor
            const extSegments = await getDfuSegments(dfuDevice._dfu, extFlashInfo.altSetting);
            if (!extSegments || !extSegments.length) {
                throw new Error('No memory segments found for external flash alt setting');
            }
            const extStart = extSegments[0].start;
            const extSize = extSegments[extSegments.length - 1].end - extStart;

            console.log(`Reading external flash: alt=${extFlashInfo.altSetting}, addr=0x${extStart.toString(16)}, size=${extSize}`);
            const extFlashData = await dfuDevice.readOverDfu({
                altSetting: extFlashInfo.altSetting,
                startAddr: extStart,
                size: extSize
            });
            console.log(`Read ${extFlashData.length} bytes from external flash`);
        
            dumps = {
                extFlash: {
                    data: extFlashData,
                    alt: extFlashInfo.altSetting,
                    start: extStart,
                    size: extSize
                }
            };
        } else {
            const intSegments = await getDfuSegments(dfuDevice._dfu, intFlashInfo.altSetting);
            if (!intSegments || !intSegments.length) {
                throw new Error('No memory segments found for external flash alt setting');
            }
            // FIXME: use last 2MB
            let extStart = intSegments[0].start;
            let extSize = intSegments[intSegments.length - 1].end - extStart;

            extStart = extStart + (extSize - 2*1024*1024);
            extSize = 2*1024*1024;

            console.log(`Reading internal flash: alt=${intFlashInfo.altSetting}, addr=0x${extStart.toString(16)}, size=${extSize}`);
            const intFlashData = await dfuDevice.readOverDfu({
                altSetting: intFlashInfo.altSetting,
                startAddr: extStart,
                size: extSize
            });
            console.log(`Read ${intFlashData.length} bytes from internal flash`);
        
            dumps = {
                extFlash: {
                    data: intFlashData,
                    alt: intFlashInfo.altSetting,
                    start: extStart,
                    size: extSize
                }
            };
        }

        await dfuDevice._dfu.setAltSetting(dumps.extFlash.alt);
        await dfuDevice._dfu._erase(dumps.extFlash.start, dumps.extFlash.size);
    } catch (err) {
        console.log(err);
        throw err;
    } finally {
        if (dfuDevice) {
            device.setWillDetach(true);
            if (dfuDevice._dfu) {
                await dfuDevice._dfu.close();
            }
            await dfuDevice.reset();
            await dfuDevice.close();
        }
    }
});

test('02_check_device_online', async function() {
    this.timeout(30000);
    try {
        const usbDevice = await device.getUsbDevice();
        await usbDevice.close();

        deviceOnline = true;
    } catch (err) {
        console.log('Device not connectable:', err.message);
    }
});

test('03_rollback_release', async function() {
    if (deviceOnline) {
        console.log('Device is online, skipping rollback');
        return;
    }

    this.timeout(10 * 60 * 1000);

    console.log('Flashing known good release...');
    await flashKnownGoodDeviceOs(device, { adapterSerial });
    console.log('Device online with known good release');

    if (process.env.DEVICE_OS_TEST_RUNNER_RELEASE) {
        console.log(`Flashing current release from ${process.env.DEVICE_OS_TEST_RUNNER_RELEASE}...`);
        await flashTestDeviceOs(device, { adapterSerial });
    } else {
        if (!currentDeviceOsVersion) {
            throw new Error('No current Device OS version available');
        }
        console.log(`Flashing current release ${currentDeviceOsVersion}...`);
        await flashDeviceOs(device, { version: currentDeviceOsVersion, app: device.testAppBinFile, adapterSerial });
    }
    console.log('Device online with current release, rollback complete');
    deviceOnline = true;
});

test('98_restore_external_flash', async function() {

    let dfuDevice = null;

    const deviceId = device.id;
    
    if (!dumps) {
        console.log('No dump available');
        return;
    }

    let ok = false;

    for (let i = 0; i < 10 && !ok; i++) {
        try {
            // Enter DFU mode via particle-usb
            const usbDevice = await device.getUsbDevice();
            await usbDevice.enterDfuMode();
            await usbDevice.close();

            dfuDevice = await openWithRetry(deviceId, { includeDfu: true });

            await dfuDevice.writeOverDfu(dumps.extFlash.data, {
                altSetting: dumps.extFlash.alt,
                startAddr: dumps.extFlash.start,
                leave: false,
                noErase: false
            });
            ok = true;
        } catch (err) {
            console.log(err);
            throw err;
        } finally {
            if (dfuDevice) {
                device.setWillDetach(true);
                if (dfuDevice._dfu) {
                    await dfuDevice._dfu.close();
                }
                await dfuDevice.reset();
                await dfuDevice.close();
            }
        }
    }
});

test('99_verify', async function() {

});
