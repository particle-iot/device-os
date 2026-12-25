'use strict';

const usb = require('particle-usb');

const PORT_RESET_DELAY = 30000;

function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
}

function usbPortPath(dev) {
    const { busNumber, portNumbers } = dev.usbDevice.internalObject;
    return `${busNumber}-${portNumbers.join('.')}`;
}

async function resetUsbPort(dev) {
    const usbDev = dev.usbDevice.internalObject;
    usbDev.open();
    try {
        // Fails if the device is enumerated again
        await new Promise((resolve) => usbDev.reset(() => resolve()));
    } finally {
        usbDev.close();
    }
}

async function openDfuDevice(deviceId, portPath, timeout = 60000) {
    const start = Date.now();
    const deadline = start + timeout;
    let portReset = false;
    let lastError = null;
    for (;;) {
        try {
            const devs = await usb.getDevices({ includeDfu: true });
            const dev = devs.find((d) => usbPortPath(d) === portPath);
            if (!dev) {
                throw new Error(`no device at USB port ${portPath}`);
            }
            if (!dev.isInDfuMode) {
                if (!portReset && Date.now() - start >= PORT_RESET_DELAY) {
                    portReset = true;
                    console.log(`${deviceId} is still in normal mode, resetting USB port ${portPath}`);
                    await resetUsbPort(dev);
                }
                throw new Error('device is in normal mode');
            }
            await dev.open();
            if (dev.id === deviceId.toLowerCase()) {
                return dev;
            }
            const id = dev.id;
            await dev.close();
            throw new Error(`found ${id} at USB port ${portPath}`);
        } catch (err) {
            lastError = err;
        }
        if (Date.now() >= deadline) {
            throw new Error(`${deviceId} is not in DFU mode: ${lastError ? lastError.message : 'timeout'}`);
        }
        await sleep(500);
    }
}

module.exports = {
    openDfuDevice,
    usbPortPath
};
