#!/usr/bin/env node
// Development helper: emits golden vectors used by the C++ unit tests.
// Uses only the Node.js built-in `crypto` module (no third-party deps).
//   node tools/gen_golden_vectors.js
'use strict';
const crypto = require('crypto');

const hex = (buf) => Buffer.from(buf).toString('hex');

// FIPS-197 Appendix C.1: AES-128 block cipher known answer.
{
  const key = Buffer.from('000102030405060708090a0b0c0d0e0f', 'hex');
  const pt = Buffer.from('00112233445566778899aabbccddeeff', 'hex');
  const cipher = crypto.createCipheriv('aes-128-ecb', key, null);
  cipher.setAutoPadding(false);
  console.log('AES128_ECB_FIPS=' + hex(Buffer.concat([cipher.update(pt), cipher.final()])));
}

// NIST SP 800-38A, AES-128 CTR example (key + initial counter block).
{
  const key = Buffer.from('2b7e151628aed2a6abf7158809cf4f3c', 'hex');
  const iv = Buffer.from('f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff', 'hex');
  const pt = Buffer.from(
    '6bc1bee22e409f96e93d7e117393172a' +
    'ae2d8a571e03ac9c9eb76fac45af8e51' +
    '30c81c46a35ce411e5fbc1191a0a52ef' +
    'f69f2445df4f9b17ad2b417be66c3710', 'hex');
  const cipher = crypto.createCipheriv('aes-128-ctr', key, iv);
  cipher.setAutoPadding(false);
  console.log('CTR_SP800_38A=' + hex(Buffer.concat([cipher.update(pt), cipher.final()])));
}

// ITU-T G.984.3 section 12.2 counter block:
//   C = (30-bit SFC << 16) | (16-bit IFC)  -> 46 bits
//   concatenate three copies (138 bits), delete the uppermost 10 bits,
//   pack the remaining 128 bits MSB-first into the AES input block.
function gponCounterBlock(sfc, ifc) {
  const counter = (BigInt(sfc) << 16n) | BigInt(ifc & 0xffff);
  let bits = '';
  for (let i = 45; i >= 0; --i) bits += ((counter >> BigInt(i)) & 1n) ? '1' : '0';
  const replicated = bits + bits + bits; // 138 bits
  const kept = replicated.slice(10);      // drop uppermost 10 bits -> 128
  const out = Buffer.alloc(16);
  for (let i = 0; i < 128; ++i) {
    if (kept[i] === '1') out[i >> 3] |= 0x80 >> (i & 7);
  }
  return out;
}

for (const [sfc, ifc] of [[0, 0], [1, 0], [0x3fffffff, 0xffff], [12345, 7], [100, 0x10]]) {
  console.log('GPON_ICB sfc=' + sfc + ' ifc=' + ifc + ' ' + hex(gponCounterBlock(sfc, ifc)));
}

// Full GPON-style AES-CTR KAT with the G.984.3 initial counter block.
{
  const key = Buffer.from('000102030405060708090a0b0c0d0e0f', 'hex');
  const iv = gponCounterBlock(100, 0x10);
  const pt = Buffer.alloc(64);
  for (let i = 0; i < 64; ++i) pt[i] = i;
  const cipher = crypto.createCipheriv('aes-128-ctr', key, iv);
  cipher.setAutoPadding(false);
  const ct = Buffer.concat([cipher.update(pt), cipher.final()]);
  console.log('GPON_CTR_KAT_IV=' + hex(iv));
  console.log('GPON_CTR_KAT_CT=' + hex(ct));
}

// CRC-8, polynomial 0x07 (x^8+x^2+x+1), init 0x00, MSB-first.
function crc8(data) {
  let crc = 0;
  for (const byte of data) {
    crc ^= byte;
    for (let i = 0; i < 8; ++i) {
      crc = (crc & 0x80) ? ((crc << 1) ^ 0x07) & 0xff : (crc << 1) & 0xff;
    }
  }
  return crc;
}
console.log('CRC8_SAMPLE=' + crc8(Buffer.from([0x01, 0x0c, 0x00, 0x01, 0x12, 0x34, 0, 0, 0, 0, 0, 0])).toString(16).padStart(2, '0'));
console.log('CRC8_SWITCH=' + crc8(Buffer.from([0x02, 0x0d, 0x01, 0x00, 0x00, 0x00, 0x05, 0, 0, 0, 0, 0])).toString(16).padStart(2, '0'));
