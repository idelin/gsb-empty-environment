// Generates known-answer vectors used by the C++ unit tests for the
// self-contained reference crypto backend (SHA-1 / HMAC-SHA1 / AES / CTS).
// Run: node tools/gen_crypto_vectors.js
const crypto = require('crypto');

function hex(buf) { return Buffer.from(buf).toString('hex'); }

console.log('sha1_empty', hex(crypto.createHash('sha1').update('').digest()));
console.log('sha1_abc', hex(crypto.createHash('sha1').update('abc').digest()));
console.log('sha1_2block', hex(crypto.createHash('sha1')
  .update('abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq').digest()));

console.log('hmac_rfc2202_1', hex(crypto.createHmac('sha1', Buffer.alloc(20, 0x0b))
  .update('Hi There').digest()));
console.log('hmac_rfc2202_2', hex(crypto.createHmac('sha1', 'Jefe')
  .update('what do ya want for nothing?').digest()));

// FIPS-197 AES block vectors.
const pt = Buffer.from('00112233445566778899aabbccddeeff', 'hex');
const k128 = Buffer.from('000102030405060708090a0b0c0d0e0f', 'hex');
let c = crypto.createCipheriv('aes-128-ecb', k128, null);
c.setAutoPadding(false);
console.log('aes128_ecb_fips', hex(Buffer.concat([c.update(pt), c.final()])));
const k256 = Buffer.from('000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f', 'hex');
c = crypto.createCipheriv('aes-256-ecb', k256, null);
c.setAutoPadding(false);
console.log('aes256_ecb_fips', hex(Buffer.concat([c.update(pt), c.final()])));

function aesEcbEnc(key, block) {
  const name = key.length === 16 ? 'aes-128-ecb' : 'aes-256-ecb';
  const ci = crypto.createCipheriv(name, key, null);
  ci.setAutoPadding(false);
  return Buffer.concat([ci.update(block), ci.final()]);
}
function xorBytes(a, b) {
  const x = Buffer.alloc(a.length);
  for (let i = 0; i < a.length; i++) x[i] = a[i] ^ b[i];
  return x;
}

// CBC-CS3 (Kerberos AES-CTS), zero IV. Output length equals input length.
function ctsCs3Encrypt(key, data) {
  const B = 16;
  if (data.length % B === 0) {
    let prev = Buffer.alloc(B);
    const out = [];
    for (let i = 0; i < data.length; i += B) {
      const e = aesEcbEnc(key, xorBytes(data.subarray(i, i + B), prev));
      out.push(e);
      prev = e;
    }
    return Buffer.concat(out);
  }
  const r = data.length % B;
  const fullBytes = Math.floor(data.length / B) * B;
  let prev = Buffer.alloc(B);
  const blocks = [];
  for (let i = 0; i < fullBytes; i += B) {
    const e = aesEcbEnc(key, xorBytes(data.subarray(i, i + B), prev));
    blocks.push(e);
    prev = e;
  }
  const ePen = blocks[blocks.length - 1];
  const partial = data.subarray(fullBytes);
  const padded = Buffer.alloc(B);
  partial.copy(padded, 0, 0, r);
  const eLast = aesEcbEnc(key, xorBytes(padded, ePen));
  return Buffer.concat([Buffer.concat(blocks.slice(0, -1)), eLast, ePen.subarray(0, r)]);
}

const ctsKey = Buffer.from('2b7e151628aed2a6abf7158809cf4f3c', 'hex');
for (const len of [16, 17, 20, 31, 32, 33, 48]) {
  const data = Buffer.from(Array.from({ length: len }, (_, i) => (i * 7 + 3) & 0xff));
  console.log(`cts128_len${len}`, hex(ctsCs3Encrypt(ctsKey, data)));
}
