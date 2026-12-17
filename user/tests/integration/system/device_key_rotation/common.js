const crypto = require('crypto');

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

module.exports = {
	getKeys,
	validateKeys
};
