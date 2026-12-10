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

// Returns the DER structure at the beginning of a buffer, without the trailing padding
function removeDerPadding(buf) {
	expect(buf.length).to.be.at.least(2);
	expect(buf[0]).to.equal(0x30); // SEQUENCE
	let len = buf[1];
	let hdrLen = 2;
	if (len & 0x80) {
		const lenBytes = len & 0x7f;
		expect(lenBytes).to.be.within(1, 2);
		len = buf.readUIntBE(2, lenBytes);
		hdrLen += lenBytes;
	}
	expect(buf.length).to.be.at.least(hdrLen + len);
	return buf.subarray(0, hdrLen + len);
}

// Checks that the public key stored in the DCT matches the private key. Both keys are hex-encoded
// contents of the respective DCT fields
function checkKeyPair(privKeyHex, pubKeyHex) {
	// The private key is stored as a SEC1 DER structure followed by padding
	const privKey = crypto.createPrivateKey({
		key: removeDerPadding(Buffer.from(privKeyHex, 'hex')),
		format: 'der',
		type: 'sec1'
	});
	const expectedPubKey = crypto.createPublicKey(privKey).export({ format: 'der', type: 'spki' });
	// The public key is stored as an SPKI DER structure aligned to the end of the field
	const pubKey = Buffer.from(pubKeyHex, 'hex');
	expect(pubKey.length).to.be.at.least(expectedPubKey.length);
	expect(pubKey.subarray(pubKey.length - expectedPubKey.length).equals(expectedPubKey)).to.be.true;
}

function getKeys() {
	expect(device.mailBox.length).to.equal(2);
	const privKey = device.mailBox.shift().d;
	const pubKey = device.mailBox.shift().d;
	expect(privKey).to.not.be.empty;
	expect(pubKey).to.not.be.empty;
	return { privKey, pubKey };
}

function envFlag(name) {
	const v = process.env[name];
	return v !== undefined && v !== '0' && v.toLowerCase() !== 'false';
}

before(function() {
	if (!envFlag('DEVICE_KEY_ROTATION_TEST')) {
		this.skip();
		return;
	}
	device = this.particle.devices[0];
});

test('01_get_original_key', async function() {
	const { privKey, pubKey } = getKeys();
	checkKeyPair(privKey, pubKey);
	origPrivKey = privKey;
	console.log(`
**************************************************************
Start the key rotation for device ${device.id} now
**************************************************************
`);
});

test('02_wait_for_key_rotation', async function() {
});

test('03_get_new_key', async function() {
	const { privKey, pubKey } = getKeys();
	expect(privKey).to.not.equal(origPrivKey);
	// The public key matches the new private key, so it has changed as well
	checkKeyPair(privKey, pubKey);
});
