#!/usr/bin/env node
// Independent BigInt reference for the CBKE/P-256 test vectors.
// This is a development-only cross-check oracle (the shipped C++ library has
// zero external dependencies); it uses only Node's built-in BigInt/crypto.
// Run: node tools/reference_vectors.js

const P = 0xffffffff00000001000000000000000000000000ffffffffffffffffffffffffn;
const N = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551n;
const A = P - 3n;
const GX = 0x6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296n;
const GY = 0x4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5n;

function modPow(a, e, m) {
  let r = 1n;
  a %= m;
  while (e > 0n) {
    if (e & 1n) r = r * a % m;
    a = a * a % m;
    e >>= 1n;
  }
  return r;
}

const invModP = (a) => modPow(((a % P) + P) % P, P - 2n, P);

function pointAdd(p, q) {
  if (p === null) return q;
  if (q === null) return p;
  const [x1, y1] = p;
  const [x2, y2] = q;
  if (x1 === x2) {
    if ((y1 + y2) % P === 0n) return null;
    const slope = (3n * x1 * x1 + A) * invModP(2n * y1) % P;
    const x3 = (slope * slope - x1 - x2) % P;
    const y3 = (slope * (x1 - x3) - y1) % P;
    return [(x3 + P) % P, (y3 + P) % P];
  }
  const slope = (y2 - y1) * invModP((x2 - x1 + P) % P) % P;
  const x3 = (slope * slope - x1 - x2) % P;
  const y3 = (slope * (x1 - x3) - y1) % P;
  return [(x3 + P) % P, (y3 + P) % P];
}

function scalarMul(k, point) {
  let result = null;
  let base = point;
  k = ((k % N) + N) % N;
  while (k > 0n) {
    if (k & 1n) result = pointAdd(result, base);
    base = pointAdd(base, base);
    k >>= 1n;
  }
  return result;
}

const hex32 = (n) => n.toString(16).padStart(64, "0");
const bytesToScalar = (bytes) => BigInt("0x" + Buffer.from(bytes).toString("hex"));

const nistD = 0xc9afa9d845ba75166b5c215767b1d6934e50c3db36e89b127b8a622b120f6721n;
const nistQ = scalarMul(nistD, [GX, GY]);
console.log("nist_Q_x =", hex32(nistQ[0]));
console.log("nist_Q_y =", hex32(nistQ[1]));
console.log("sqrt_exp =", hex32((P + 1n) / 4n));

// Fixed deterministic ECMQV session vector consumed by tests/test_cbke.cpp.
const dI = bytesToScalar(Array.from({ length: 32 }, (_, i) => i));
const eI = bytesToScalar(Array.from({ length: 32 }, (_, i) => 0x20 + i));
const dR = bytesToScalar(Array.from({ length: 32 }, (_, i) => 0x40 + i));
const eR = bytesToScalar(Array.from({ length: 32 }, (_, i) => 0x60 + i));

const QI = scalarMul(dI, [GX, GY]);
const EI = scalarMul(eI, [GX, GY]);
const QR = scalarMul(dR, [GX, GY]);
const ER = scalarMul(eR, [GX, GY]);

const HALF = 1n << 128n;
const w = (point) => HALF + (point[0] & (HALF - 1n));
const wEI = w(EI);
const wER = w(ER);

const uI = (eI + wEI * dI) % N;
const vR = (eR + wER * dR) % N;
const zI = scalarMul(uI, pointAdd(ER, scalarMul(wER, QR)))[0];
const zR = scalarMul(vR, pointAdd(EI, scalarMul(wEI, QI)))[0];

console.log("ecmqv_QI_x =", hex32(QI[0]));
console.log("ecmqv_QI_y =", hex32(QI[1]));
console.log("ecmqv_EI_x =", hex32(EI[0]));
console.log("ecmqv_EI_y =", hex32(EI[1]));
console.log("ecmqv_QR_x =", hex32(QR[0]));
console.log("ecmqv_QR_y =", hex32(QR[1]));
console.log("ecmqv_ER_x =", hex32(ER[0]));
console.log("ecmqv_ER_y =", hex32(ER[1]));
console.log("ecmqv_Z    =", hex32(zI), zI === zR ? "MATCH" : "MISMATCH");

const crypto = require("crypto");
const sha256 = (s) => crypto.createHash("sha256").update(s).digest("hex");
console.log("sha256_abc =", sha256("abc"));
console.log("hmac_rfc4231 =", crypto.createHmac("sha256", Buffer.alloc(20, 0x0b))
  .update("Hi There").digest("hex"));
