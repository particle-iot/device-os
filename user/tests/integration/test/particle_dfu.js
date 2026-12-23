'use strict';

const usb = require('particle-usb');

function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
}

function usbPortPath(dev) {
    const { busNumber, portNumbers } = dev.usbDevice.internalObject;
    return `${busNumber}-${portNumbers.join('.')}`;
}

async function openDfuDevice(deviceId, portPath, timeout = 60000) {
    const deadline = Date.now() + timeout;
    let lastError = null;
    for (;;) {
        try {
            const devs = await usb.getDevices({ includeDfu: true });
            const dev = devs.find((d) => usbPortPath(d) === portPath);
            if (!dev) {
                throw new Error(`no device at USB port ${portPath}`);
            }
            if (!dev.isInDfuMode) {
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
