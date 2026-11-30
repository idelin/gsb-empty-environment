import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { decodeCbor, encodeCbor, CborMap } from "../src/cbor.ts";
import {
  COSE_ALG_EDDSA,
  COSE_ALG_ES256,
  COSE_ALG_RS256,
  decodeCosePublicKey,
  verifyCoseSignature,
} from "../src/cose.ts";
import { CoseDecodeError, SignatureVerificationError } from "../src/errors.ts";
import {
  coseKeyFromPublicKey,
  generateKey,
  signWithKey,
} from "./fixtures.ts";

const algorithms = [
  { alg: COSE_ALG_ES256, name: "ES256" },
  { alg: COSE_ALG_EDDSA, name: "EdDSA" },
  { alg: COSE_ALG_RS256, name: "RS256" },
];

for (const { alg, name } of algorithms) {
  test(`${name}: decodes a real COSE_Key and verifies a real signature`, () => {
    const key = generateKey(alg);
    const cose = coseKeyFromPublicKey(key.publicKey, alg);
    const decoded = decodeCosePublicKey(cose);
    assert.equal(decoded.alg, alg);
    assert.equal(decoded.key.type, "public");

    const data = createHash("sha256").update("authenticator-data").digest();
    const signature = signWithKey(key, data);
    assert.doesNotThrow(() => verifyCoseSignature(decoded, data, signature));
    assert.throws(
      () => verifyCoseSignature(decoded, createHash("sha256").update("tampered").digest(), signature),
      (error: unknown) => error instanceof SignatureVerificationError,
    );
  });
}

test("rejects COSE data that is not deterministic CBOR", () => {
  assert.throws(
    () => decodeCosePublicKey(Uint8Array.of(0x18, 0x05)),
    (error: unknown) => error instanceof CoseDecodeError,
  );
});

test("rejects a COSE_Key that is not a map", () => {
  assert.throws(
    () => decodeCosePublicKey(encodeCbor([1, 2, 3])),
    (error: unknown) => error instanceof CoseDecodeError,
  );
});

test("rejects algorithms outside the whitelist", () => {
  const key = generateKey(COSE_ALG_ES256);
  const cose = coseKeyFromPublicKey(key.publicKey, COSE_ALG_ES256);
  assert.throws(
    () => decodeCosePublicKey(cose, [COSE_ALG_RS256]),
    (error: unknown) =>
      error instanceof CoseDecodeError &&
      (error as Error).message.includes("whitelist"),
  );
});

test("rejects mismatched kty/alg/curve combinations", () => {
  const ec = generateKey(COSE_ALG_ES256);
  const ecMap = decodeCbor(coseKeyFromPublicKey(ec.publicKey, COSE_ALG_ES256)) as CborMap;

  const wrongAlg = mutateMap(ecMap, new Map<number, unknown>([[3, COSE_ALG_RS256]]));
  assert.throws(() => decodeCosePublicKey(wrongAlg), CoseDecodeError);

  const wrongCrv = mutateMap(ecMap, new Map<number, unknown>([[-1, 2]]));
  assert.throws(() => decodeCosePublicKey(wrongCrv), CoseDecodeError);

  const unknownKty = mutateMap(ecMap, new Map<number, unknown>([[1, 4]]));
  assert.throws(() => decodeCosePublicKey(unknownKty), CoseDecodeError);
});

test("rejects wrong-length EC coordinates and malformed fields", () => {
  const ec = generateKey(COSE_ALG_ES256);
  const ecMap = decodeCbor(coseKeyFromPublicKey(ec.publicKey, COSE_ALG_ES256)) as CborMap;
  const shortX = mutateMap(ecMap, new Map<number, unknown>([[-2, new Uint8Array(16)]]));
  assert.throws(() => decodeCosePublicKey(shortX), CoseDecodeError);

  const integerX = mutateMap(ecMap, new Map<number, unknown>([[-2, 123]]));
  assert.throws(() => decodeCosePublicKey(integerX), CoseDecodeError);

  const missingAlg = encodeCbor(
    new Map(
      Array.from(ecMap.entries()).filter(([label]) => label !== 3) as [
        unknown,
        unknown,
      ][],
    ),
  );
  assert.throws(() => decodeCosePublicKey(missingAlg), CoseDecodeError);
});

test("rejects RSA keys below 2048 bits", () => {
  // Hand-build an RSA COSE map with a short modulus.
  const cose = encodeCbor(
    new Map<number, unknown>([
      [1, 3],
      [3, COSE_ALG_RS256],
      [-1, new Uint8Array(128)],
      [-2, new Uint8Array([1, 0, 1])],
    ]),
  );
  assert.throws(() => decodeCosePublicKey(cose), CoseDecodeError);
});

test("rejects unknown and private-use COSE labels", () => {
  const ec = generateKey(COSE_ALG_ES256);
  const ecMap = decodeCbor(coseKeyFromPublicKey(ec.publicKey, COSE_ALG_ES256)) as CborMap;
  const unknown = mutateMap(ecMap, new Map<number, unknown>([[99, new Uint8Array(4)]]));
  assert.throws(() => decodeCosePublicKey(unknown), CoseDecodeError);

  const privateLabel = mutateMap(
    ecMap,
    new Map<number, unknown>([[-4, new Uint8Array(4)]]),
  );
  assert.throws(() => decodeCosePublicKey(privateLabel), CoseDecodeError);

  const textLabel = encodeCbor(
    new Map<unknown, unknown>([
      ...Array.from(ecMap.entries()),
      ["kid", new Uint8Array(4)],
    ]),
  );
  assert.throws(() => decodeCosePublicKey(textLabel), CoseDecodeError);
});

test("ES256 rejects signatures that are not 64 raw bytes", () => {
  const key = generateKey(COSE_ALG_ES256);
  const decoded = decodeCosePublicKey(
    coseKeyFromPublicKey(key.publicKey, COSE_ALG_ES256),
  );
  assert.throws(
    () =>
      verifyCoseSignature(
        decoded,
        new Uint8Array([1, 2, 3]),
        new Uint8Array(63),
      ),
    SignatureVerificationError,
  );
});

test("ES256 DER conversion handles r/s with the high bit set", () => {
  // A real P-256 signature will randomly produce high-bit integers; verify
  // many signatures round-trip instead of hard-coding one DER blob.
  const key = generateKey(COSE_ALG_ES256);
  const decoded = decodeCosePublicKey(
    coseKeyFromPublicKey(key.publicKey, COSE_ALG_ES256),
  );
  let highBitObserved = false;
  for (let attempt = 0; attempt < 20 && !highBitObserved; attempt += 1) {
    const data = new Uint8Array(32);
    crypto.getRandomValues(data);
    const signature = signWithKey(key, data);
    highBitObserved = (signature[0] & 0x80) !== 0 || (signature[32] & 0x80) !== 0;
    assert.doesNotThrow(() => verifyCoseSignature(decoded, data, signature));
  }
  assert.ok(highBitObserved, "test expected at least one high-bit r/s value");
});

function mutateMap(original: CborMap, overrides: Map<number, unknown>): Uint8Array {
  const merged = new Map<unknown, unknown>();
  for (const [key, value] of original.entries()) {
    merged.set(key, value);
  }
  for (const [key, value] of overrides.entries()) {
    merged.set(key, value);
  }
  return encodeCbor(merged);
}
