import { X509Certificate } from "node:crypto";
import { AttestationError } from "./errors.ts";
import { CborMap } from "./cbor.ts";

// DER encoding of OID 1.3.6.1.4.1.45724.1.1.4 (id-fido-gen-ce-aaguid).
export const AAGUID_EXTENSION_OID_DER = Uint8Array.from([
  0x06, 0x0b, 0x2b, 0x06, 0x01, 0x04, 0x01, 0x82, 0xe5, 0x1c, 0x01, 0x01, 0x04,
]);

export interface PackedAttestationStatement {
  readonly alg: number;
  readonly signature: Uint8Array;
  readonly certificate: X509Certificate | null;
}

export function parsePackedStatement(
  statementMap: CborMap,
  now: number,
): PackedAttestationStatement {
  const alg = statementMap.get("alg");
  if (typeof alg !== "number" || !Number.isInteger(alg)) {
    throw new AttestationError("packed attestation statement requires integer alg");
  }
  const signature = statementMap.get("sig");
  if (!(signature instanceof Uint8Array) || signature.length === 0) {
    throw new AttestationError("packed attestation statement requires byte string sig");
  }

  const x5c = statementMap.get("x5c");
  if (x5c === undefined) {
    return { alg, signature, certificate: null };
  }
  if (!Array.isArray(x5c) || x5c.length === 0) {
    throw new AttestationError("packed x5c must be a non-empty CBOR array");
  }
  for (const item of x5c) {
    if (!(item instanceof Uint8Array)) {
      throw new AttestationError("packed x5c entries must be byte strings");
    }
  }

  const leafDer = x5c[0];
  let certificate: X509Certificate;
  try {
    certificate = new X509Certificate(leafDer);
  } catch (cause) {
    throw new AttestationError("packed attestation certificate is not valid DER", {
      cause,
    });
  }

  const validFrom = Date.parse(certificate.validFrom);
  const validTo = Date.parse(certificate.validTo);
  if (Number.isNaN(validFrom) || Number.isNaN(validTo)) {
    throw new AttestationError("packed attestation certificate has invalid validity dates");
  }
  if (now < validFrom || now > validTo) {
    throw new AttestationError("packed attestation certificate is not currently valid");
  }

  return { alg, signature, certificate };
}

export function certificatePublicKey(certificate: X509Certificate) {
  return certificate.publicKey;
}

/**
 * If the id-fido-gen-ce-aaguid extension is present it must contain exactly
 * the credential AAGUID. Absence of the extension is permitted.
 */
export function assertAaguidExtension(certificate: X509Certificate, aaguid: Uint8Array): void {
  const der = certificate.raw;
  const oidIndex = indexOfBytes(der, AAGUID_EXTENSION_OID_DER);
  if (oidIndex < 0) {
    return;
  }
  const extValueHeader = oidIndex + AAGUID_EXTENSION_OID_DER.length;
  // Expect OCTET STRING (0x04, len 0x12) wrapping another OCTET STRING
  // (0x04, len 0x10) holding the 16-byte AAGUID.
  if (
    der[extValueHeader] !== 0x04 ||
    der[extValueHeader + 1] !== 0x12 ||
    der[extValueHeader + 2] !== 0x04 ||
    der[extValueHeader + 3] !== 0x10
  ) {
    throw new AttestationError("malformed id-fido-gen-ce-aaguid extension");
  }
  const embedded = der.subarray(extValueHeader + 4, extValueHeader + 20);
  if (embedded.length !== 16 || !constantTimeBytesEqual(embedded, aaguid)) {
    throw new AttestationError(
      "attestation certificate AAGUID extension does not match credential AAGUID",
    );
  }
}

function indexOfBytes(haystack: Uint8Array, needle: Uint8Array): number {
  outer: for (let index = 0; index <= haystack.length - needle.length; index += 1) {
    for (let offset = 0; offset < needle.length; offset += 1) {
      if (haystack[index + offset] !== needle[offset]) {
        continue outer;
      }
    }
    return index;
  }
  return -1;
}

function constantTimeBytesEqual(left: Uint8Array, right: Uint8Array): boolean {
  if (left.length !== right.length) {
    return false;
  }
  let diff = 0;
  for (let index = 0; index < left.length; index += 1) {
    diff |= left[index] ^ right[index];
  }
  return diff === 0;
}
