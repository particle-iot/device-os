/*
 * Device key rotation test.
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

timeout(30 * 60 * 1000); // See KEY_ROTATION_TOTAL_TIMEOUT in device_key_rotation.cpp

const crypto = require('crypto');

let origPrivKey;
let device;

// Gets the length of the DER structure at the beginning of a buffer
function derLength(buf) {
	expect(buf.length).to.be.at.least(2);
	expect(buf[0]).to.equal(0x30); // SEQUENCE
	let len = buf[1];
	let hdrLen = 2;
	if (len & 0x80) {
		const lenBytes = len & 0x7f;
		expect(lenBytes).to.be.within(1, 2);
		expect(buf.length).to.be.at.least(hdrLen + lenBytes);
		len = buf.readUIntBE(hdrLen, lenBytes);
		hdrLen += lenBytes;
	}
	expect(buf.length).to.be.at.least(hdrLen + len);
	return hdrLen + len;
}

// Gets the device's private and public keys from the mailbox
function getKeys(device) {
	expect(device.mailBox.length).to.be.at.least(2);
	const privData = Buffer.from(device.mailBox.shift().d, 'hex');
	const pubData = Buffer.from(device.mailBox.shift().d, 'hex');

	// The private key is stored at the beginning of its DCT section followed by padding
	const privKey = privData.subarray(0, derLength(privData));

	// The public key is stored at the end of its DCT section preceded by zero bytes
	let offs = 0;
	while (offs < pubData.length && pubData[offs] === 0) {
		++offs;
	}
	expect(offs).to.be.below(pubData.length);
	const pubKey = pubData.subarray(offs);
	expect(derLength(pubKey)).to.equal(pubKey.length);

	return [privKey, pubKey];
}

// Validates that a public key matches a private key
function validateKeys(privKey, pubKey) {
	const key = crypto.createPrivateKey({ key: privKey, format: 'der', type: 'sec1' });
	const expectedPubKey = crypto.createPublicKey(key).export({ format: 'der', type: 'spki' });
	expect(pubKey).to.deep.equal(expectedPubKey);
}

function isEnvFlagSet(name) {
	const v = process.env[name];
	return v !== undefined && v !== '0' && v.toLowerCase() !== 'false';
}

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
