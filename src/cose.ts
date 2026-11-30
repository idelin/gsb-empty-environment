import { createPublicKey, type KeyObject, verify as cryptoVerify } from "node:crypto";
import { CoseDecodeError, SignatureVerificationError } from "./errors.ts";
import { base64urlEncode } from "./encoding.ts";
import { CborMap, decodeCbor, isCborMap } from "./cbor.ts";

// RFC 9052 / RFC 9053 COSE labels.
export const COSE_KTY = 1;
export const COSE_ALG = 3;
export const COSE_CRV = -1;
export const COSE_X = -2;
export const COSE_Y = -3;
export const COSE_N = -1;
export const COSE_E = -2;

const KTY_OKP = 1;
const KTY_EC2 = 2;
const KTY_RSA = 3;

const CRV_P256 = 1;
const CRV_ED25519 = 6;

export const COSE_ALG_ES256 = -7;
export const COSE_ALG_EDDSA = -8;
export const COSE_ALG_RS256 = -257;

export const DEFAULT_ALGORITHM_WHITELIST: readonly number[] = [
  COSE_ALG_ES256,
  COSE_ALG_EDDSA,
  COSE_ALG_RS256,
];

export interface CosePublicKey {
  readonly alg: number;
  readonly key: KeyObject;
  readonly coseKey: CborMap;
}

export function decodeCosePublicKey(
  rawCoseKey: Uint8Array,
  algorithmWhitelist: readonly number[] = DEFAULT_ALGORITHM_WHITELIST,
): CosePublicKey {
  let decoded: unknown;
  try {
    decoded = decodeCbor(rawCoseKey);
  } catch (cause) {
    throw new CoseDecodeError("COSE_Key is not valid deterministic CBOR", { cause });
  }
  if (!isCborMap(decoded)) {
    throw new CoseDecodeError("COSE_Key must be a CBOR map");
  }
  const coseKey = decoded;

  const kty = readInteger(coseKey, COSE_KTY, "kty");
  const alg = readInteger(coseKey, COSE_ALG, "alg");
  if (!algorithmWhitelist.includes(alg)) {
    throw new CoseDecodeError(`COSE alg ${alg} is not in the algorithm whitelist`);
  }

  let key: KeyObject;
  switch (kty) {
    case KTY_EC2:
      assertAllowedLabels(coseKey, [COSE_KTY, COSE_ALG, COSE_CRV, COSE_X, COSE_Y]);
      key = importEc2Key(coseKey, alg);
      break;
    case KTY_OKP:
      assertAllowedLabels(coseKey, [COSE_KTY, COSE_ALG, COSE_CRV, COSE_X]);
      key = importOkpKey(coseKey, alg);
      break;
    case KTY_RSA:
      assertAllowedLabels(coseKey, [COSE_KTY, COSE_ALG, COSE_N, COSE_E]);
      key = importRsaKey(coseKey, alg);
      break;
    default:
      throw new CoseDecodeError(`unsupported COSE kty ${kty}`);
  }

  if (key.type !== "public") {
    throw new CoseDecodeError("COSE_Key must describe a public key");
  }

  return Object.freeze({ alg, key, coseKey });
}

function importEc2Key(coseKey: CborMap, alg: number): KeyObject {
  if (alg !== COSE_ALG_ES256) {
    throw new CoseDecodeError(`EC2 key cannot be used with alg ${alg}`);
  }
  const crv = readInteger(coseKey, COSE_CRV, "crv");
  if (crv !== CRV_P256) {
    throw new CoseDecodeError(`unsupported EC2 crv ${crv}; only P-256 is accepted`);
  }
  const x = readBytes(coseKey, COSE_X, "x", 32);
  const y = readBytes(coseKey, COSE_Y, "y", 32);
  return createPublicKey({
    format: "jwk",
    key: {
      kty: "EC",
      crv: "P-256",
      x: base64urlEncode(x),
      y: base64urlEncode(y),
      ext: true,
    },
  });
}

function importOkpKey(coseKey: CborMap, alg: number): KeyObject {
  if (alg !== COSE_ALG_EDDSA) {
    throw new CoseDecodeError(`OKP key cannot be used with alg ${alg}`);
  }
  const crv = readInteger(coseKey, COSE_CRV, "crv");
  if (crv !== CRV_ED25519) {
    throw new CoseDecodeError(`unsupported OKP crv ${crv}; only Ed25519 is accepted`);
  }
  const x = readBytes(coseKey, COSE_X, "x", 32);
  return createPublicKey({
    format: "jwk",
    key: {
      kty: "OKP",
      crv: "Ed25519",
      x: base64urlEncode(x),
      ext: true,
    },
  });
}

function importRsaKey(coseKey: CborMap, alg: number): KeyObject {
  if (alg !== COSE_ALG_RS256) {
    throw new CoseDecodeError(`RSA key cannot be used with alg ${alg}`);
  }
  const n = readBytes(coseKey, COSE_N, "n");
  const e = readBytes(coseKey, COSE_E, "e");
  if (n.length < 256) {
    throw new CoseDecodeError("RSA modulus smaller than 2048 bits is rejected");
  }
  return createPublicKey({
    format: "jwk",
    key: {
      kty: "RSA",
      n: base64urlEncode(n),
      e: base64urlEncode(e),
      ext: true,
    },
  });
}

function readInteger(map: CborMap, label: number, name: string): number {
  const value = map.get(label);
  if (typeof value !== "number" || !Number.isInteger(value)) {
    throw new CoseDecodeError(`COSE ${name} (label ${label}) must be an integer`);
  }
  return value;
}

/** Reject unknown, private-use or non-integer COSE labels for the key type. */
function assertAllowedLabels(map: CborMap, allowed: readonly number[]): void {
  for (const key of map.keys()) {
    if (typeof key !== "number" || !Number.isInteger(key) || !allowed.includes(key)) {
      throw new CoseDecodeError(
        `COSE_Key contains unsupported label ${String(key)} for this key type`,
      );
    }
  }
}

function readBytes(
  map: CborMap,
  label: number,
  name: string,
  exactLength?: number,
): Uint8Array {
  const value = map.get(label);
  if (!(value instanceof Uint8Array)) {
    throw new CoseDecodeError(`COSE ${name} (label ${label}) must be a byte string`);
  }
  if (exactLength !== undefined && value.length !== exactLength) {
    throw new CoseDecodeError(
      `COSE ${name} must be ${exactLength} bytes, got ${value.length}`,
    );
  }
  return value;
}

/**
 * Verify an assertion/attestation signature with a decoded COSE public key.
 * ES256 accepts IEEE P-1363 raw signatures and converts them to DER for
 * node:crypto; EdDSA and RS256 use their native signature encodings.
 */
export function verifyCoseSignature(
  publicKey: CosePublicKey,
  signedData: Uint8Array,
  signature: Uint8Array,
): void {
  let valid: boolean;
  switch (publicKey.alg) {
    case COSE_ALG_ES256: {
      if (signature.length !== 64) {
        throw new SignatureVerificationError(
          `ES256 raw signature must be 64 bytes, got ${signature.length}`,
        );
      }
      const der = rawEcdsaToDer(signature);
      valid = cryptoVerify("sha256", signedData, publicKey.key, der);
      break;
    }
    case COSE_ALG_EDDSA:
      valid = cryptoVerify(null, signedData, publicKey.key, signature);
      break;
    case COSE_ALG_RS256:
      valid = cryptoVerify("sha256", signedData, publicKey.key, signature);
      break;
    default:
      throw new SignatureVerificationError(
        `unsupported signature alg ${publicKey.alg}`,
      );
  }
  if (!valid) {
    throw new SignatureVerificationError("signature verification failed");
  }
}

function rawEcdsaToDer(raw: Uint8Array): Uint8Array {
  const r = raw.subarray(0, 32);
  const s = raw.subarray(32, 64);
  const encodeUnsigned = (value: Uint8Array): Uint8Array => {
    const needsPadding = value[0] & 0x80;
    const contentLength = value.length + (needsPadding ? 1 : 0);
    const output = new Uint8Array(2 + contentLength);
    output[0] = 0x02;
    output[1] = contentLength;
    output.set(value, 2 + (needsPadding ? 1 : 0));
    return output;
  };
  const encodedR = encodeUnsigned(r);
  const encodedS = encodeUnsigned(s);
  const sequenceLength = encodedR.length + encodedS.length;
  const der = new Uint8Array(2 + sequenceLength);
  der[0] = 0x30;
  der[1] = sequenceLength;
  der.set(encodedR, 2);
  der.set(encodedS, 2 + encodedR.length);
  return der;
}
