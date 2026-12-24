'use strict';
/* eslint no-undef: 'off' */

const { UsbCdcPort } = require('../../test/usb_cdc');
const { platformForName } = require('../../test/platform_util');
const { UsbfsDevice } = require('../../test/usbfs');
const { openDfuDevice, usbPortPath } = require('../../test/particle_dfu');

suite('USB');
platform('gen3', 'gen4');
systemThread('enabled');
timeout(8 * 60 * 1000);

const DFU_MODE_TIMEOUT = 4 * 60 * 1000;

// Control request types (system_control.h)
const CTRL_REQUEST_ECHO = 1;
const CTRL_REQUEST_APP_CUSTOM = 10;
const CTRL_REQUEST_DEVICE_ID = 20;
const CTRL_REQUEST_SYSTEM_VERSION = 30;
const CTRL_REQUEST_DIAGNOSTIC_INFO = 100;

// USB control request channel protocol (usb_control_request_channel.cpp)
const PARTICLE_BREQUEST = 0x50;
const SERVICE_INIT = 1;
const SERVICE_CHECK = 2;
const SERVICE_SEND = 3;
const SERVICE_RECV = 4;
const SERVICE_RESET = 5;
const SERVICE_MIN_WLENGTH = 64;
const STATUS_OK = 0;
const STATUS_PENDING = 2;
const STATUS_NOT_FOUND = 5;

// CDC class requests
const CDC_SET_LINE_CODING = 0x20;
const CDC_GET_LINE_CODING = 0x21;
const CDC_LINE_CODING_SIZE = 7;

// Microsoft OS descriptors (usbd_wcid.h)
const WCID_VENDOR_CODE = 0xee;
const MSFT_STRING_INDEX = 0xee;
const WCID_GUID = '{20b6cfa4-6dc7-468a-a8db-faa7c23ddea5}';
const WCID_EXT_COMPAT_ID = 0x0004;
const WCID_EXT_PROPERTIES = 0x0005;
const WCID_EXT_PROPERTIES_DUMMY_SIZE = 10;

// DFU 1.1 and DfuSe (usbd_dfu.h)
const DFU_DNLOAD = 1;
const DFU_UPLOAD = 2;
const DFU_GETSTATUS = 3;
const DFU_CLRSTATUS = 4;
const DFU_STATE_IDLE = 2;
const DFU_STATE_ERROR = 10;
const DFU_STATUS_OK = 0x00;
const DFU_STATUS_ERR_UNKNOWN = 0x0e;
const DFU_INTERFACE_CLASS = 0xfe;
const DFU_INTERFACE_SUBCLASS = 0x01;
const DFU_FUNCTIONAL_DESCRIPTOR_TYPE = 0x21;
const DFUSE_COMMAND_GET_COMMAND = 0x00;
const DFUSE_COMMAND_SET_ADDRESS_POINTER = 0x21;
const DFUSE_COMMAND_ERASE = 0x41;

const HOST_RESET_ITERATIONS = 5;
const FINAL_CDC_DATA = Buffer.from('usb-final');

const BUS_RESET_SETTLE_TIME = 2000;

let device = null;
let cdc = null;
let platformInfo = null;

function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
}

function echoPayload(size, seed = 0) {
    const chars = '0123456789abcdefghijklmnopqrstuvwxyz';
    let data = '';
    for (let i = 0; i < size; ++i) {
        data += chars[(i + seed) % chars.length];
    }
    return data;
}

// Decodes a null-terminated/padded UTF-16LE descriptor field
function readUtf16Z(buf, offset, length) {
    return buf.subarray(offset, offset + length).toString('utf16le').replace(/\0+$/, '');
}

// Decodes a null-padded ASCII descriptor field
function readAsciiZ(buf, offset, length) {
    return buf.subarray(offset, offset + length).toString('ascii').replace(/\0+$/, '');
}

function rawUsbDevice(usbDev) {
    return usbDev.usbDevice.internalObject;
}

function controlTransfer(usbDev, bmRequestType, bRequest, wValue, wIndex, dataOrLength) {
    return new Promise((resolve, reject) => {
        rawUsbDevice(usbDev).controlTransfer(bmRequestType, bRequest, wValue, wIndex, dataOrLength,
            (err, data) => (err ? reject(err) : resolve(data)));
    });
}

function getStringDescriptor(usbDev, index) {
    return new Promise((resolve, reject) => {
        rawUsbDevice(usbDev).getStringDescriptor(index, (err, value) => (err ? reject(err) : resolve(value)));
    });
}

async function expectStall(transfer) {
    let error = null;
    try {
        await transfer;
    } catch (err) {
        error = err;
    }
    expect(error, 'expected the request to be stalled').to.exist;
    const stalled = error.code === 'EPIPE' /* usbfs */ || error.message === 'LIBUSB_TRANSFER_STALL';
    expect(stalled, error.message).to.be.true;
}

// DFU interface alternate settings and wTransferSize from the DFU functional
// descriptor, which follows the last alternate setting
function parseDfuInterface(conf) {
    const alts = [];
    let transferSize = null;
    for (const iface of conf.interfaces) {
        for (const alt of iface) {
            if (alt.bInterfaceClass !== DFU_INTERFACE_CLASS || alt.bInterfaceSubClass !== DFU_INTERFACE_SUBCLASS) {
                continue;
            }
            alts.push(alt);
            const extra = alt.extra || Buffer.alloc(0);
            for (let offs = 0; offs + 7 <= extra.length && extra[offs] > 0; offs += extra[offs]) {
                if (extra[offs + 1] === DFU_FUNCTIONAL_DESCRIPTOR_TYPE) {
                    transferSize = extra.readUInt16LE(offs + 5); // wTransferSize
                }
            }
        }
    }
    return { alts, transferSize };
}

async function dfuGetStatus(raw, iface) {
    const data = await raw.controlTransfer({ bmRequestType: 0xa1, bRequest: DFU_GETSTATUS, wIndex: iface, length: 6 });
    expect(data.length).to.equal(6);
    return { status: data.readUInt8(0) /* bStatus */, state: data.readUInt8(4) /* bState */ };
}

async function expectDfuErrorAndClear(raw, iface) {
    expect(await dfuGetStatus(raw, iface)).to.deep.equal({ status: DFU_STATUS_ERR_UNKNOWN, state: DFU_STATE_ERROR });
    await raw.controlTransfer({ bmRequestType: 0x21, bRequest: DFU_CLRSTATUS, wIndex: iface });
    expect(await dfuGetStatus(raw, iface)).to.deep.equal({ status: DFU_STATUS_OK, state: DFU_STATE_IDLE });
}

async function getRawStringDescriptor(raw, index) {
    const data = await raw.controlTransfer({ bmRequestType: 0x80, bRequest: 0x06 /* GET_DESCRIPTOR */,
        wValue: 0x0300 | index, wIndex: 0x0409, length: 255 });
    expect(data.length).to.be.at.least(2);
    expect(data.readUInt8(1)).to.equal(0x03); // bDescriptorType: string
    return readUtf16Z(data, 2, Math.min(data.readUInt8(0), data.length) - 2);
}

async function leaveDfuMode(portPath) {
    let dfuDev = null;
    try {
        dfuDev = await openDfuDevice(device.id, portPath, 30000);
        device.setWillDetach(true);
        await dfuDev.reset();
    } catch (err) {
        console.log(`Failed to leave DFU mode: ${err.message}`);
    } finally {
        if (dfuDev) {
            await dfuDev.close();
        }
    }
}

// The vendor (control) interface is hardcoded to interface 2 on nRF52840 and
// registered first (interface 0) on rtl872x, followed by the CDC comm/data
// interface pair
function findInterfaces(conf) {
    const ifaces = {};
    for (const alts of conf.interfaces) {
        for (const iface of alts) {
            if (iface.bAlternateSetting !== 0) {
                continue;
            }
            if (iface.bInterfaceClass === 0xff && iface.bInterfaceSubClass === 0xff && iface.bInterfaceProtocol === 0xff) {
                ifaces.control = iface;
            } else if (iface.bInterfaceClass === 0x02) { // Communications
                ifaces.cdcComm = iface;
            } else if (iface.bInterfaceClass === 0x0a) { // CDC Data
                ifaces.cdcData = iface;
            }
        }
    }
    return ifaces;
}

// Parses the service reply layout defined in usb_control_request_channel.cpp
function parseServiceReply(data) {
    expect(data.length).to.be.at.least(6);
    const rep = {};
    rep.flags = data.readUInt32LE(0);
    expect(rep.flags & 0x01).to.equal(0x01); // STATUS is mandatory
    rep.status = data.readUInt16LE(4);
    let offs = 6;
    if (rep.flags & 0x02) { // ID
        rep.id = data.readUInt16LE(offs);
        offs += 2;
    }
    if (rep.flags & 0x04) { // SIZE
        rep.size = data.readUInt32LE(offs);
        offs += 4;
    }
    if (rep.flags & 0x08) { // RESULT
        rep.result = data.readInt32LE(offs);
        offs += 4;
    }
    return rep;
}

async function waitServiceRequest(usbDev, id, rep, timeout = 5000) {
    const deadline = Date.now() + timeout;
    while (rep.status === STATUS_PENDING) {
        expect(Date.now()).to.be.below(deadline);
        await sleep(100);
        rep = parseServiceReply(await controlTransfer(usbDev, 0xc0, SERVICE_CHECK, 0, id, SERVICE_MIN_WLENGTH));
    }
    return rep;
}

async function systemEcho(usbDev, payload, timeout = 30000) {
    const rep = await usbDev.sendControlRequest(CTRL_REQUEST_ECHO, payload, { timeout });
    expect(rep.result).to.equal(0);
    expect(rep.data).to.equal(payload);
}

// Reopens the runner's USB handle until the control channel answers an echo.
// Covers both the nRF52840 case (the handle survives a bus reset) and the
// rtl872x case (the device detaches and re-enumerates 1-2 s after a reset)
async function recoverControlChannel(timeoutMs = 120000) {
    const deadline = Date.now() + timeoutMs;
    let lastError = null;
    for (;;) {
        try {
            const usbDev = await device.getUsbDevice();
            await systemEcho(usbDev, 'recovery-probe', 5000);
            return usbDev;
        } catch (err) {
            lastError = err;
            try {
                await device.close();
            } catch (_) {
                // Retry with a fresh handle
            }
        }
        if (Date.now() >= deadline) {
            throw new Error(`USB control channel did not recover: ${lastError ? lastError.message : 'timeout'}`);
        }
        await sleep(500);
    }
}

before(function() {
    device = this.particle.devices[0];
    if (!device) {
        throw new Error('No device assigned to this test');
    }
    platformInfo = platformForName(device.platform.name);
    cdc = new UsbCdcPort(device.id);
});

after(async function() {
    if (cdc) {
        await cdc.close();
    }
});

test('USB_00_SystemEchoShort', async function() {
    const usbDev = await device.getUsbDevice();
    // Payloads up to USB_REQUEST_MAX_POOLED_BUFFER_SIZE (64) are allocated
    // synchronously from the system pool in ISR context
    for (const size of [1, 63, 64]) {
        await systemEcho(usbDev, echoPayload(size, size));
    }
});

test('USB_01_SystemEchoLarge', async function() {
    const usbDev = await device.getUsbDevice();
    // Payloads above 64 bytes are allocated asynchronously on the device;
    // above 4096 bytes the host splits the payload into multiple SEND/RECV
    // control transfers
    for (const size of [65, 512, 4096, 4097, 10000]) {
        await systemEcho(usbDev, echoPayload(size, size));
    }
});

test('USB_02_SystemEchoConcurrent', async function() {
    const usbDev = await device.getUsbDevice();
    // The device serves up to USB_REQUEST_MAX_ACTIVE_COUNT (4) requests
    const payloads = [0, 1, 2, 3].map((i) => echoPayload(512 + i * 256, i));
    const reps = await Promise.all(payloads.map((p) => usbDev.sendControlRequest(CTRL_REQUEST_ECHO, p, { timeout: 30000 })));
    for (let i = 0; i < reps.length; ++i) {
        expect(reps[i].result).to.equal(0);
        expect(reps[i].data).to.equal(payloads[i]);
    }
});

test('USB_03_AppCustomEcho', async function() {
    const usbDev = await device.getUsbDevice();
    // Unlike CTRL_REQUEST_ECHO, this round-trips through the application's
    // custom request handler (the test runner's request handler on the device)
    for (const size of [16, 6000]) {
        const payload = echoPayload(size, size);
        const rep = await usbDev.sendControlRequest(CTRL_REQUEST_APP_CUSTOM, JSON.stringify({ c: 'e', d: payload }),
            { timeout: 30000 });
        expect(rep.result).to.equal(0);
        expect(JSON.parse(rep.data)).to.equal(payload);
    }
});

test('USB_04_AppCustomEchoDeferred', async function() {
    const usbDev = await device.getUsbDevice();
    // Each request is completed by the device application loop after the
    // requested delay, so the host observes it as PENDING across multiple
    // CHECK polls. The first-issued request has the longest delay, making the
    // completion order the reverse of the issue order.
    const delays = [2500, 1600, 900, 300];
    const start = Date.now();
    const completionOrder = [];
    const reps = await Promise.all(delays.map(async (delay, i) => {
        const payload = echoPayload(128, i);
        const rep = await usbDev.sendControlRequest(CTRL_REQUEST_APP_CUSTOM,
            JSON.stringify({ c: 'e', d: payload, t: delay }), { timeout: 30000 });
        expect(Date.now() - start).to.be.at.least(delay);
        completionOrder.push(i);
        return { rep, payload };
    }));
    for (const { rep, payload } of reps) {
        expect(rep.result).to.equal(0);
        expect(JSON.parse(rep.data)).to.equal(payload);
    }
    expect(completionOrder).to.deep.equal([3, 2, 1, 0]);
});

test('USB_05_DiagnosticInfo', async function() {
    const usbDev = await device.getUsbDevice();
    const rep = await usbDev.sendControlRequest(CTRL_REQUEST_DIAGNOSTIC_INFO, null, { timeout: 30000 });
    expect(rep.result).to.equal(0);
    // The reply is JSON-formatted diagnostic data
    const info = JSON.parse(rep.data.toString());
    expect(info).to.be.an('object').that.is.not.empty;
});

test('USB_06_RawVendorRequests', async function() {
    expect(device.mailBox).to.have.lengthOf(1);
    const version = device.mailBox[0].d;
    expect(version).to.be.a('string').that.is.not.empty;
    const usbDev = await device.getUsbDevice();
    // Synchronous vendor requests served directly from the EP0 setup handler
    const id = await controlTransfer(usbDev, 0xc0, PARTICLE_BREQUEST, 0, CTRL_REQUEST_DEVICE_ID, SERVICE_MIN_WLENGTH);
    expect(id.toString().toLowerCase()).to.equal(device.id.toLowerCase());
    const ver = await controlTransfer(usbDev, 0xc0, PARTICLE_BREQUEST, 0, CTRL_REQUEST_SYSTEM_VERSION, SERVICE_MIN_WLENGTH);
    expect(ver.toString()).to.equal(version);
});

test('USB_07_ServiceRequestCancellation', async function() {
    const usbDev = await device.getUsbDevice();
    // Start an ECHO request but never send its payload
    let rep = parseServiceReply(await controlTransfer(usbDev, 0xc0, SERVICE_INIT, 128 /* payload size */,
        CTRL_REQUEST_ECHO, SERVICE_MIN_WLENGTH));
    expect(rep.status).to.be.oneOf([STATUS_OK, STATUS_PENDING]);
    expect(rep.id).to.be.a('number');
    const id = rep.id;
    try {
        // Wait for the asynchronous buffer allocation to complete
        rep = await waitServiceRequest(usbDev, id, rep);
        expect(rep.status).to.equal(STATUS_OK);
    } finally {
        // Always cancel so a failure does not leak one of the 4 request slots
        rep = parseServiceReply(await controlTransfer(usbDev, 0xc0, SERVICE_RESET, 0, id, SERVICE_MIN_WLENGTH));
    }
    expect(rep.status).to.equal(STATUS_OK);
    // The device no longer knows about the cancelled request
    rep = parseServiceReply(await controlTransfer(usbDev, 0xc0, SERVICE_CHECK, 0, id, SERVICE_MIN_WLENGTH));
    expect(rep.status).to.equal(STATUS_NOT_FOUND);
});

test('USB_08_DeviceDescriptor', async function() {
    const usbDev = await device.getUsbDevice();
    const desc = rawUsbDevice(usbDev).deviceDescriptor;
    expect(desc.idVendor).to.equal(Number.parseInt(platformInfo.usb.vendorId, 16));
    expect(desc.idProduct).to.equal(Number.parseInt(platformInfo.usb.productId, 16));
    const serial = await getStringDescriptor(usbDev, desc.iSerialNumber);
    expect(serial.toLowerCase()).to.equal(device.id.toLowerCase());
});

test('USB_09_InterfaceLayout', async function() {
    const usbDev = await device.getUsbDevice();
    const conf = rawUsbDevice(usbDev).configDescriptor;
    const ifaces = findInterfaces(conf);
    expect(ifaces.control, 'vendor control interface').to.exist;
    expect(ifaces.cdcComm, 'CDC communications interface').to.exist;
    expect(ifaces.cdcData, 'CDC data interface').to.exist;
    const numbers = [ifaces.control, ifaces.cdcComm, ifaces.cdcData].map((iface) => iface.bInterfaceNumber);
    expect(new Set(numbers).size).to.equal(3);
});

test('USB_10_MsftOsStringDescriptor', async function() {
    const usbDev = await device.getUsbDevice();
    // The MS OS string descriptor is a regular string descriptor at index 0xee:
    // bLength, bDescriptorType, qwSignature ("MSFT100"), bMS_VendorCode, padding
    const data = await controlTransfer(usbDev, 0x80, 0x06 /* GET_DESCRIPTOR */, 0x0300 | MSFT_STRING_INDEX, 0, 255);
    expect(data.readUInt8(0)).to.equal(18); // bLength
    expect(data.readUInt8(1)).to.equal(0x03); // bDescriptorType: string
    expect(readUtf16Z(data, 2, 14)).to.equal('MSFT100'); // qwSignature
    expect(data.readUInt8(16)).to.equal(WCID_VENDOR_CODE); // bMS_VendorCode
});

test('USB_11_WcidCompatIdDescriptor', async function() {
    const usbDev = await device.getUsbDevice();
    const controlIface = findInterfaces(rawUsbDevice(usbDev).configDescriptor).control.bInterfaceNumber;
    // Extended Compat ID OS descriptor: a 16-byte header followed by one
    // 24-byte function section (usbd_wcid.h)
    const data = await controlTransfer(usbDev, 0xc0, WCID_VENDOR_CODE, 0, 0x0004 /* Extended Compat ID */, 0x28);
    expect(data.length).to.equal(0x28);
    expect(data.readUInt32LE(0)).to.equal(0x28); // dwLength
    expect(data.readUInt16LE(4)).to.equal(0x0100); // bcdVersion
    expect(data.readUInt16LE(6)).to.equal(0x0004); // wIndex
    expect(data.readUInt8(8)).to.equal(1); // bCount, followed by 7 reserved bytes
    const func = data.subarray(16); // The single function section
    expect(func.readUInt8(0)).to.equal(controlIface); // bFirstInterfaceNumber
    expect(readAsciiZ(func, 2, 8)).to.equal('WINUSB'); // compatibleID
    expect(readAsciiZ(func, 10, 8)).to.equal(''); // subCompatibleID

    // Extended Properties OS descriptor: a 10-byte header followed by one
    // custom property section holding the DeviceInterfaceGUIDs registry value.
    // It is requested with recipient=interface, which Linux usbfs may refuse
    // to route, so verify opportunistically
    let props = null;
    try {
        props = await controlTransfer(usbDev, 0xc1, WCID_VENDOR_CODE, controlIface, WCID_EXT_PROPERTIES, 0x92);
    } catch (err) {
        console.log(`Skipping extended properties descriptor check: ${err.message}`);
        return;
    }
    expect(props.length).to.equal(0x92);
    expect(props.readUInt32LE(0)).to.equal(0x92); // dwLength
    expect(props.readUInt16LE(4)).to.equal(0x0100); // bcdVersion
    expect(props.readUInt16LE(6)).to.equal(0x0005); // wIndex
    expect(props.readUInt16LE(8)).to.equal(1); // wCount
    let offs = 10; // The single custom property section starts here
    offs += 4; // dwSize
    expect(props.readUInt32LE(offs)).to.equal(7); // dwPropertyDataType: REG_MULTI_SZ
    offs += 4;
    const nameLength = props.readUInt16LE(offs); // wPropertyNameLength
    offs += 2;
    expect(readUtf16Z(props, offs, nameLength)).to.equal('DeviceInterfaceGUIDs'); // bPropertyName
    offs += nameLength;
    const dataLength = props.readUInt32LE(offs); // dwPropertyDataLength
    offs += 4;
    expect(offs + dataLength).to.be.at.most(props.length);
    // bPropertyData: a REG_MULTI_SZ holding a single GUID
    expect(readUtf16Z(props, offs, dataLength).toLowerCase()).to.equal(WCID_GUID);
});

test('USB_12_EnterListeningMode', async function() {
    const usbDev = await device.getUsbDevice();
    await usbDev.enterListeningMode();
    expect(await usbDev.getDeviceMode()).to.equal('LISTENING');
    // Control requests keep working in listening mode
    await systemEcho(usbDev, echoPayload(128, 7));
});

test('USB_13_DeviceObservesListeningMode', async function() {
    // The device-side test verified Network.listening() while this side kept
    // the device in listening mode; now leave it
    const usbDev = await device.getUsbDevice();
    await usbDev.leaveListeningMode();
    expect(await usbDev.getDeviceMode()).to.equal('NORMAL');
});

test('USB_14_DeviceObservesNormalMode', async function() {
    // Device-side assertions only
});

test('USB_15_HostBusResetRecovery', async function() {
    for (let i = 0; i < HOST_RESET_ITERATIONS; ++i) {
        const usbDev = await recoverControlChannel();
        try {
            await new Promise((resolve, reject) => {
                rawUsbDevice(usbDev).reset((err) => (err ? reject(err) : resolve()));
            });
        } catch (err) {
            // Expected on rtl872x: a bus reset makes the device detach and
            // re-attach its whole USB stack, invalidating the handle
            console.log(`Bus reset ${i}: ${err.message}`);
        }
        await sleep(BUS_RESET_SETTLE_TIME);
    }
    await recoverControlChannel();
});

test('USB_16_DeviceEndBeginStress', async function() {
    // The device ran several Serial.end()/begin() re-enumeration cycles before
    // this test body
    await recoverControlChannel();
    const devicePath = await cdc.open();
    console.log(`Opened USB CDC port ${devicePath} for ${device.id}`);
    cdc.discardInput();
});

test('USB_17_FinalCdcSanity', async function() {
    const data = await cdc.read(FINAL_CDC_DATA.length);
    expect(data.equals(FINAL_CDC_DATA)).to.be.true;
    const usbDev = await device.getUsbDevice();
    await systemEcho(usbDev, echoPayload(512, 15));
});

test('USB_18_StringDescriptors', async function() {
    const usbDev = await device.getUsbDevice();

    const desc = rawUsbDevice(usbDev).deviceDescriptor;
    expect(desc.iManufacturer).to.equal(1);
    expect(desc.iProduct).to.equal(2);
    expect(desc.iSerialNumber).to.equal(3);

    const manufacturer = await getStringDescriptor(usbDev, 1);
    expect(manufacturer).to.equal('Particle');

    const product = await getStringDescriptor(usbDev, 2);
    expect(product).to.be.a('string').that.is.not.empty;
    const norm = (s) => s.toLowerCase().replace(/[^a-z0-9]/g, '');
    const normalizedProduct = norm(product);
    const productNames = [platformInfo.name, ...(platformInfo.aliases || [])].map(norm);
    expect(productNames.some((n) => normalizedProduct.includes(n)),
        `expected product string "${product}" to include one of: ${productNames.join(', ')}`).to.be.true;

    const conf = rawUsbDevice(usbDev).configDescriptor;
    expect(conf.iConfiguration).to.equal(4);
    const configuration = await getStringDescriptor(usbDev, 4);
    expect(configuration).to.be.a('string').that.is.not.empty;

    const vendorIface = findInterfaces(conf).control;
    expect(vendorIface, 'vendor control interface').to.exist;
    expect(vendorIface.iInterface).to.be.above(0);
    const controlInterface = await getStringDescriptor(usbDev, vendorIface.iInterface);
    expect(controlInterface).to.include('Control Interface');

    let rejected = false;
    try {
        await getStringDescriptor(usbDev, 0xf0);
    } catch (err) {
        rejected = true;
    }
    expect(rejected).to.be.true;
});

test('USB_19_WcidExtPropertiesOtherInterface', async function() {
    const usbDev = await device.getUsbDevice();
    const raw = rawUsbDevice(usbDev);
    const cdcCommIface = findInterfaces(raw.configDescriptor).cdcComm.bInterfaceNumber;
    // An Extended Properties request for an interface other than the vendor control interface
    // is either stalled or answered with at most one zero-filled EP0 packet
    let data = null;
    try {
        data = await controlTransfer(usbDev, 0xc1, WCID_VENDOR_CODE, cdcCommIface, WCID_EXT_PROPERTIES, 4096);
    } catch (err) {
        expect(err.message).to.equal('LIBUSB_TRANSFER_STALL');
        return;
    }
    expect(data.length).to.be.at.most(raw.deviceDescriptor.bMaxPacketSize0);
    expect(data.every((b) => b === 0)).to.be.true;
});

test('USB_20_DfuRequests', async function() {
    if (!UsbfsDevice.isSupported()) {
        this.skip();
    }
    const usbDev = await device.getUsbDevice();
    const portPath = usbPortPath(usbDev);

    let raw = null;
    try {
        const t1 = Date.now();
        await usbDev.enterDfuMode({ noReconnectWait: true });
        await usbDev.close();

        const dfuDev = await openDfuDevice(device.id, portPath, DFU_MODE_TIMEOUT);
        console.log(`Device entered DFU mode in ${((Date.now() - t1) / 1000).toFixed(1)} s`);
        const dfuUsbDev = rawUsbDevice(dfuDev);
        const desc = dfuUsbDev.deviceDescriptor;
        const { alts, transferSize } = parseDfuInterface(dfuUsbDev.configDescriptor);
        raw = new UsbfsDevice(dfuUsbDev.busNumber, dfuUsbDev.deviceAddress);
        await dfuDev.close();

        expect(desc.idVendor).to.equal(Number.parseInt(platformInfo.dfu.vendorId, 16));
        expect(desc.idProduct).to.equal(Number.parseInt(platformInfo.dfu.productId, 16));
        const altSettings = alts.map((alt) => alt.bAlternateSetting);
        for (const storage of platformInfo.dfu.storage) {
            expect(altSettings, `${storage.type} alternate setting`).to.include(storage.alt);
        }
        expect(transferSize).to.be.a('number').that.is.above(0);
        const iface = alts[0].bInterfaceNumber;
        raw.open();
        raw.claimInterface(iface);
        expect(await dfuGetStatus(raw, iface)).to.deep.equal({ status: DFU_STATUS_OK, state: DFU_STATE_IDLE });

        // DFU_UPLOAD with wBlockNum 0 returns the supported DfuSe commands
        const commands = await raw.controlTransfer({ bmRequestType: 0xa1, bRequest: DFU_UPLOAD, wValue: 0, wIndex: iface,
            length: transferSize });
        expect([...commands.subarray(0, 3)]).to.deep.equal([DFUSE_COMMAND_GET_COMMAND, DFUSE_COMMAND_SET_ADDRESS_POINTER,
            DFUSE_COMMAND_ERASE]);
        expect(await dfuGetStatus(raw, iface)).to.deep.equal({ status: DFU_STATUS_OK, state: DFU_STATE_IDLE });

        // DFU_UPLOAD and DFU_DNLOAD with wLength above wTransferSize
        for (const wLength of [transferSize + 1, 0xffff]) {
            await expectStall(raw.controlTransfer({ bmRequestType: 0xa1, bRequest: DFU_UPLOAD, wValue: 0, wIndex: iface,
                length: wLength }));
            await expectDfuErrorAndClear(raw, iface);
            await expectStall(raw.controlTransfer({ bmRequestType: 0x21, bRequest: DFU_DNLOAD, wValue: 0, wIndex: iface,
                data: Buffer.alloc(wLength) }));
            await expectDfuErrorAndClear(raw, iface);
        }

        // MS OS descriptor replies are as long as the descriptor, not wLength
        const compatId = await raw.controlTransfer({ bmRequestType: 0xc0, bRequest: WCID_VENDOR_CODE,
            wIndex: WCID_EXT_COMPAT_ID, length: transferSize });
        expect(compatId.length).to.be.at.least(16).and.below(transferSize);
        expect(compatId.readUInt32LE(0)).to.equal(compatId.length); // dwLength
        const props = await raw.controlTransfer({ bmRequestType: 0xc1, bRequest: WCID_VENDOR_CODE, wValue: iface,
            wIndex: WCID_EXT_PROPERTIES, length: transferSize });
        expect(props.length).to.be.at.least(10).and.below(transferSize);
        expect(props.readUInt32LE(0)).to.equal(props.length); // dwLength
        const dummy = await raw.controlTransfer({ bmRequestType: 0xc1, bRequest: WCID_VENDOR_CODE, wValue: iface + 1,
            wIndex: WCID_EXT_PROPERTIES, length: transferSize });
        expect(dummy.length).to.equal(WCID_EXT_PROPERTIES_DUMMY_SIZE);
        expect(dummy.every((b) => b === 0)).to.be.true;

        // Each alternate setting has a DfuSe memory layout string, and there
        // is no string right after the last one
        let lastIndex = 0;
        for (const alt of alts) {
            expect(alt.iInterface).to.be.above(0);
            const name = await getRawStringDescriptor(raw, alt.iInterface);
            expect(name.startsWith('@'), `alt ${alt.bAlternateSetting}: "${name}"`).to.be.true;
            lastIndex = Math.max(lastIndex, alt.iInterface);
        }
        await expectStall(getRawStringDescriptor(raw, lastIndex + 1));
        expect(await dfuGetStatus(raw, iface)).to.deep.equal({ status: DFU_STATUS_OK, state: DFU_STATE_IDLE });
    } finally {
        if (raw) {
            raw.close();
        }
        await leaveDfuMode(portPath);
    }
});

test('USB_21_ControlChannelAfterDfu', async function() {
    const usbDev = await recoverControlChannel();
    expect(await usbDev.getDeviceMode()).to.equal('NORMAL');
    await systemEcho(usbDev, echoPayload(512, 21));
});

test('USB_22_ServiceRequestDirection', async function() {
    const usbDev = await device.getUsbDevice();
    const payload = Buffer.from(echoPayload(SERVICE_MIN_WLENGTH * 2, 22));
    let rep = parseServiceReply(await controlTransfer(usbDev, 0xc0, SERVICE_INIT, payload.length, CTRL_REQUEST_ECHO,
        SERVICE_MIN_WLENGTH));
    expect(rep.status).to.be.oneOf([STATUS_OK, STATUS_PENDING]);
    const id = rep.id;
    let done = false;
    try {
        rep = await waitServiceRequest(usbDev, id, rep);
        expect(rep.status).to.equal(STATUS_OK);
        // SEND is host-to-device only
        for (const wLength of [payload.length, SERVICE_MIN_WLENGTH]) {
            await expectStall(controlTransfer(usbDev, 0xc0, SERVICE_SEND, 0, id, wLength));
        }
        await controlTransfer(usbDev, 0x40, SERVICE_SEND, 0, id, payload);
        rep = parseServiceReply(await controlTransfer(usbDev, 0xc0, SERVICE_CHECK, 0, id, SERVICE_MIN_WLENGTH));
        rep = await waitServiceRequest(usbDev, id, rep, 30000);
        expect(rep.status).to.equal(STATUS_OK);
        expect(rep.result).to.equal(0);
        expect(rep.size).to.equal(payload.length);
        // RECV is device-to-host only. Up to SERVICE_MIN_WLENGTH bytes the HAL receives the data
        // stage before passing the request to the channel, so the request is not stalled
        await expectStall(controlTransfer(usbDev, 0x40, SERVICE_RECV, 0, id, Buffer.alloc(payload.length)));
        try {
            await controlTransfer(usbDev, 0x40, SERVICE_RECV, 0, id, Buffer.alloc(SERVICE_MIN_WLENGTH));
        } catch (err) {
            expect(err.message).to.equal('LIBUSB_TRANSFER_STALL');
        }
        const data = await controlTransfer(usbDev, 0xc0, SERVICE_RECV, 0, id, payload.length);
        done = true;
        expect(data.equals(payload)).to.be.true;
    } finally {
        if (!done) {
            await controlTransfer(usbDev, 0xc0, SERVICE_RESET, 0, id, SERVICE_MIN_WLENGTH);
        }
    }
    rep = parseServiceReply(await controlTransfer(usbDev, 0xc0, SERVICE_CHECK, 0, id, SERVICE_MIN_WLENGTH));
    expect(rep.status).to.equal(STATUS_NOT_FOUND);
    await systemEcho(usbDev, echoPayload(512, 22));
});

test('USB_23_CdcLineCodingRequests', async function() {
    if (process.platform !== 'linux') {
        this.skip();
    }
    if (cdc) {
        await cdc.close();
        cdc = null;
    }
    const usbDev = await device.getUsbDevice();
    const raw = rawUsbDevice(usbDev);
    const cdcCommIface = findInterfaces(raw.configDescriptor).cdcComm.bInterfaceNumber;
    const iface = raw.interface(cdcCommIface);
    const driverActive = iface.isKernelDriverActive();
    if (driverActive) {
        iface.detachKernelDriver();
    }
    try {
        iface.claim();
        try {
            const lineCoding = await controlTransfer(usbDev, 0xa1, CDC_GET_LINE_CODING, 0, cdcCommIface,
                CDC_LINE_CODING_SIZE);
            expect(lineCoding.length).to.equal(CDC_LINE_CODING_SIZE);
            for (const wLength of [CDC_LINE_CODING_SIZE + 1, 24, raw.deviceDescriptor.bMaxPacketSize0]) {
                await expectStall(controlTransfer(usbDev, 0x21, CDC_SET_LINE_CODING, 0, cdcCommIface,
                    Buffer.alloc(wLength)));
            }
            expect(await controlTransfer(usbDev, 0xa1, CDC_GET_LINE_CODING, 0, cdcCommIface, CDC_LINE_CODING_SIZE))
                .to.deep.equal(lineCoding);
            await controlTransfer(usbDev, 0x21, CDC_SET_LINE_CODING, 0, cdcCommIface, lineCoding);
            expect(await controlTransfer(usbDev, 0xa1, CDC_GET_LINE_CODING, 0, cdcCommIface, CDC_LINE_CODING_SIZE))
                .to.deep.equal(lineCoding);
        } finally {
            await new Promise((resolve) => iface.release(() => resolve()));
        }
    } finally {
        if (driverActive) {
            iface.attachKernelDriver();
        }
    }
    await systemEcho(usbDev, echoPayload(512, 23));
});
