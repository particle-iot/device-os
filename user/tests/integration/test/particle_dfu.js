'use strict';

const usb = require('particle-usb');

function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
}

async function openDfuDevice(deviceId, timeout = 60000) {
    const deadline = Date.now() + timeout;
    let lastError = null;
    for (;;) {
        try {
            const dev = await usb.openDeviceById(deviceId, { includeDfu: true });
            if (dev.isInDfuMode) {
                return dev;
            }
            await dev.close();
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
    openDfuDevice
};
