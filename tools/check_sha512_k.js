#!/usr/bin/env node
// Verify the SHA-512 K constants transcribed in src/crypto_sha.cpp against
// the FIPS 180-4 definition: first 64 fractional bits of cbrt(prime).
"use strict";
const fs = require("fs");
const path = require("path");

function firstPrimes(n) {
  const primes = [];
  for (let x = 2; primes.length < n; x++) {
    let isP = true;
    for (let d = 2; BigInt(d) * BigInt(d) <= BigInt(x); d++) {
      if (x % d === 0) { isP = false; break; }
    }
    if (isP) primes.push(BigInt(x));
  }
  return primes;
}

function icbrt(x) {
  let lo = 0n, hi = 1n << 96n;
  while (lo + 1n < hi) {
    const mid = (lo + hi) / 2n;
    if (mid * mid * mid <= x) lo = mid; else hi = mid;
  }
  return lo;
}

const MASK = (1n << 64n) - 1n;
const expected = firstPrimes(80).map((p) => {
  const y = icbrt(p * (1n << 192n)); // cbrt(p) * 2^64, floored
  return (y & MASK).toString(16).padStart(16, "0");
});

const src = fs.readFileSync(
  path.join(__dirname, "..", "src", "crypto_sha.cpp"), "utf8");
const block = src.split("kSha512K[80] = {")[1].split("};")[0];
const actual = [...block.matchAll(/0x([0-9a-fA-F]{16})ULL/g)].map((m) =>
  m[1].toLowerCase());

let mismatches = 0;
for (let i = 0; i < 80; i++) {
  if (actual[i] !== expected[i]) {
    mismatches++;
    console.log(`K[${i}] mismatch: source=${actual[i]} expected=${expected[i]}`);
  }
}
console.log(`checked ${actual.length} constants, ${mismatches} mismatches`);
process.exit(mismatches ? 1 : 0);
