'use strict';

const fs = require('fs');
const os = require('os');

// linux/usbdevice_fs.h
const USBDEVFS_URB_TYPE_CONTROL = 2;
const SETUP_SIZE = 8;
const ENDPOINT_DIR_IN = 0x80;
const REAP_POLL_INTERVAL = 5;
const DISCARD_REAP_ATTEMPTS = 200;

const ERRNO_NAMES = new Map(Object.entries(os.constants.errno).map(([name, code]) => [code, name]));

let native = null;

function loadNative() {
    if (native) {
        return native;
    }
    const koffi = require('koffi');
    const libc = koffi.load('libc.so.6');
    const urbType = koffi.struct('usbdevfs_urb', {
        type: 'uint8',
        endpoint: 'uint8',
        status: 'int',
        flags: 'uint',
        buffer: 'void *',
        buffer_length: 'int',
        actual_length: 'int',
        start_frame: 'int',
        number_of_packets: 'int',
        error_count: 'int',
        signr: 'uint',
        usercontext: 'void *'
    });
    const ioc = (dir, nr, size) => ((dir << 30) | (size << 16) | (0x55 /* 'U' */ << 8) | nr) >>> 0;
    native = {
        koffi,
        urbType,
        ioctl: libc.func('int ioctl(int fd, unsigned long request, ...)'),
        SUBMITURB: ioc(2, 10, koffi.sizeof(urbType)),
        DISCARDURB: ioc(0, 11, 0),
        REAPURBNDELAY: ioc(1, 13, koffi.sizeof('void *')),
        CLAIMINTERFACE: ioc(2, 15, 4),
        RELEASEINTERFACE: ioc(2, 16, 4)
    };
    return native;
}

function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
}

class UsbfsError extends Error {
    constructor(op, errno) {
        const code = ERRNO_NAMES.get(errno) || `errno ${errno}`;
        super(`${op} failed: ${code}`);
        this.errno = errno;
        this.code = code;
    }
}

class UsbfsDevice {
    static isSupported() {
        return process.platform === 'linux';
    }

    constructor(busNumber, deviceAddress) {
        this._path = `/dev/bus/usb/${String(busNumber).padStart(3, '0')}/${String(deviceAddress).padStart(3, '0')}`;
        this._fd = null;
        this._claimed = new Set();
        this._orphans = new Map();
    }

    get path() {
        return this._path;
    }

    open() {
        loadNative();
        this._fd = fs.openSync(this._path, 'r+');
    }

    close() {
        if (this._fd === null) {
            return;
        }
        for (const iface of this._claimed) {
            try {
                this._ioctlInterface('RELEASEINTERFACE', iface);
            } catch (_) {
                // The device may be gone already
            }
        }
        this._claimed.clear();
        fs.closeSync(this._fd);
        this._fd = null;
        for (const { buf, urb } of this._orphans.values()) {
            native.koffi.free(buf);
            native.koffi.free(urb);
        }
        this._orphans.clear();
    }

    claimInterface(iface) {
        this._ioctlInterface('CLAIMINTERFACE', iface);
        this._claimed.add(iface);
    }

    // Returns the received data for IN transfers and the number of bytes sent
    // for OUT transfers. Throws UsbfsError with code EPIPE when the device
    // stalls the transfer
    async controlTransfer({ bmRequestType, bRequest, wValue = 0, wIndex = 0, data = null, length = 0, timeout = 2000 }) {
        const { koffi, urbType, ioctl } = loadNative();
        const isIn = !!(bmRequestType & ENDPOINT_DIR_IN);
        const wLength = isIn ? length : (data ? data.length : 0);
        if (wLength > 0xffff) {
            throw new RangeError(`wLength ${wLength} does not fit in 16 bits`);
        }
        const size = SETUP_SIZE + wLength;
        const buf = koffi.alloc('uint8', size);
        const urb = koffi.alloc(urbType, 1);
        const reaped = koffi.alloc('void *', 1);
        const urbAddress = koffi.address(urb);
        let inFlight = false;
        try {
            const view = Buffer.from(koffi.view(buf, size));
            view.fill(0);
            view.writeUInt8(bmRequestType, 0);
            view.writeUInt8(bRequest, 1);
            view.writeUInt16LE(wValue, 2);
            view.writeUInt16LE(wIndex, 4);
            view.writeUInt16LE(wLength, 6);
            if (!isIn && data) {
                Buffer.from(data).copy(view, SETUP_SIZE);
            }
            koffi.encode(urb, urbType, {
                type: USBDEVFS_URB_TYPE_CONTROL,
                endpoint: 0,
                status: 0,
                flags: 0,
                buffer: buf,
                buffer_length: size,
                actual_length: 0,
                start_frame: 0,
                number_of_packets: 0,
                error_count: 0,
                signr: 0,
                usercontext: null
            });
            if (ioctl(this._fd, native.SUBMITURB, 'void *', urb) < 0) {
                throw new UsbfsError('SUBMITURB', koffi.errno());
            }
            inFlight = true;
            const deadline = Date.now() + timeout;
            while (inFlight) {
                const address = this._reap(reaped);
                if (address === urbAddress) {
                    inFlight = false;
                } else if (address === null) {
                    if (Date.now() >= deadline) {
                        ioctl(this._fd, native.DISCARDURB, 'void *', urb);
                        for (let i = 0; i < DISCARD_REAP_ATTEMPTS && inFlight; ++i) {
                            const discarded = this._reap(reaped);
                            if (discarded === urbAddress) {
                                inFlight = false;
                            } else if (discarded === null) {
                                await sleep(REAP_POLL_INTERVAL);
                            }
                        }
                        throw new UsbfsError('control transfer', os.constants.errno.ETIMEDOUT);
                    }
                    await sleep(REAP_POLL_INTERVAL);
                }
            }
            const result = koffi.decode(urb, urbType);
            if (result.status < 0) {
                throw new UsbfsError('control transfer', -result.status);
            }
            if (isIn) {
                return Buffer.from(view.subarray(SETUP_SIZE, SETUP_SIZE + result.actual_length));
            }
            return result.actual_length;
        } finally {
            if (inFlight) {
                this._orphans.set(urbAddress, { buf, urb });
            } else {
                koffi.free(buf);
                koffi.free(urb);
            }
            koffi.free(reaped);
        }
    }

    // Returns the address of the reaped URB or null if no URB has completed.
    // A URB left in flight by a timed out transfer is freed once reaped
    _reap(reaped) {
        const { koffi, ioctl } = native;
        if (ioctl(this._fd, native.REAPURBNDELAY, 'void *', reaped) < 0) {
            const errno = koffi.errno();
            if (errno === os.constants.errno.EAGAIN) {
                return null;
            }
            throw new UsbfsError('REAPURBNDELAY', errno);
        }
        const address = koffi.address(koffi.decode(reaped, 'void *'));
        const orphan = this._orphans.get(address);
        if (orphan) {
            this._orphans.delete(address);
            koffi.free(orphan.buf);
            koffi.free(orphan.urb);
        }
        return address;
    }

    _ioctlInterface(op, iface) {
        const { koffi, ioctl } = native;
        const arg = koffi.alloc('uint', 1);
        try {
            koffi.encode(arg, 'uint', iface);
            if (ioctl(this._fd, native[op], 'void *', arg) < 0) {
                throw new UsbfsError(op, koffi.errno());
            }
        } finally {
            koffi.free(arg);
        }
    }
}

module.exports = {
    UsbfsDevice,
    UsbfsError
};
