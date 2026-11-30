import { createHash } from "node:crypto";
import { AuthenticatorDataError } from "./errors.ts";
import { CborMap, decodeCbor, decodeCborItem, isCborMap } from "./cbor.ts";

// WebAuthn authenticator data flag bits.
export const FLAG_UP = 0x01; // bit 0: User Present
export const FLAG_UV = 0x04; // bit 2: User Verified
export const FLAG_BE = 0x08; // bit 3: Backup Eligibility
export const FLAG_BS = 0x10; // bit 4: Backup State
export const FLAG_AT = 0x40; // bit 6: Attested Credential Data included
export const FLAG_ED = 0x80; // bit 7: Extension Data included

const KNOWN_FLAG_MASK = FLAG_UP | FLAG_UV | FLAG_BE | FLAG_BS | FLAG_AT | FLAG_ED;

export interface AttestedCredentialData {
  readonly aaguid: Uint8Array;
  readonly credentialId: Uint8Array;
  readonly credentialPublicKey: Uint8Array;
}

export interface ParsedAuthenticatorData {
  readonly rpIdHash: Uint8Array;
  readonly flags: number;
  readonly up: boolean;
  readonly uv: boolean;
  readonly be: boolean;
  readonly bs: boolean;
  readonly at: boolean;
  readonly ed: boolean;
  readonly signCount: number;
  readonly attestedCredentialData: AttestedCredentialData | null;
  readonly extensions: CborMap | null;
  readonly raw: Uint8Array;
}

export function parseAuthenticatorData(raw: Uint8Array): ParsedAuthenticatorData {
  if (raw.length < 37) {
    throw new AuthenticatorDataError(
      `authenticatorData must be at least 37 bytes, got ${raw.length}`,
    );
  }

  const rpIdHash = raw.subarray(0, 32);
  const flags = raw[32];
  const signCount = readUint32Be(raw, 33);
  let offset = 37;

  const up = (flags & FLAG_UP) !== 0;
  const uv = (flags & FLAG_UV) !== 0;
  const be = (flags & FLAG_BE) !== 0;
  const bs = (flags & FLAG_BS) !== 0;
  const at = (flags & FLAG_AT) !== 0;
  const ed = (flags & FLAG_ED) !== 0;

  // Bits 1 and 5 are reserved and must be zero.
  if ((flags & ~KNOWN_FLAG_MASK) !== 0) {
    throw new AuthenticatorDataError("authenticatorData flags contain reserved bits");
  }

  let attestedCredentialData: AttestedCredentialData | null = null;
  if (at) {
    if (raw.length - offset < 18) {
      throw new AuthenticatorDataError("truncated attestedCredentialData");
    }
    const aaguid = raw.subarray(offset, offset + 16);
    offset += 16;
    const credentialIdLength = readUint16Be(raw, offset);
    offset += 2;
    if (credentialIdLength === 0) {
      throw new AuthenticatorDataError("credential ID must not be empty");
    }
    if (raw.length - offset < credentialIdLength) {
      throw new AuthenticatorDataError("credential ID exceeds authenticatorData length");
    }
    const credentialId = raw.subarray(offset, offset + credentialIdLength);
    offset += credentialIdLength;

    const cborStart = offset;
    let credentialMap: unknown;
    let consumed: number;
    try {
      const item = decodeCborItem(raw, cborStart);
      credentialMap = item.value;
      consumed = item.length;
    } catch (cause) {
      throw new AuthenticatorDataError(
        "attested credential public key is not deterministic CBOR",
        { cause },
      );
    }
    if (!isCborMap(credentialMap)) {
      throw new AuthenticatorDataError("credential public key must be a CBOR map");
    }
    offset = cborStart + consumed;
    const credentialPublicKey = raw.subarray(cborStart, offset);
    attestedCredentialData = Object.freeze({
      aaguid,
      credentialId,
      credentialPublicKey,
    });
  }

  let extensions: CborMap | null = null;
  if (ed) {
    if (offset >= raw.length) {
      throw new AuthenticatorDataError("ED flag set but extension data is missing");
    }
    let decoded: unknown;
    try {
      decoded = decodeCbor(raw.subarray(offset));
    } catch (cause) {
      throw new AuthenticatorDataError(
        "authenticator extensions are not deterministic CBOR",
        { cause },
      );
    }
    if (!isCborMap(decoded)) {
      throw new AuthenticatorDataError("authenticator extensions must be a CBOR map");
    }
    extensions = decoded;
    offset = raw.length;
  }

  if (offset !== raw.length) {
    throw new AuthenticatorDataError("trailing bytes in authenticatorData");
  }

  return Object.freeze({
    rpIdHash,
    flags,
    up,
    uv,
    be,
    bs,
    at,
    ed,
    signCount,
    attestedCredentialData,
    extensions,
    raw,
  });
}

export function expectedRpIdHash(rpId: string): Uint8Array {
  const digest = createHash("sha256").update(rpId, "utf8").digest();
  return Uint8Array.from(digest);
}

function readUint16Be(raw: Uint8Array, offset: number): number {
  return (raw[offset] << 8) | raw[offset + 1];
}

function readUint32Be(raw: Uint8Array, offset: number): number {
  return (
    raw[offset] * 0x1000000 +
    ((raw[offset + 1] << 16) | (raw[offset + 2] << 8) | raw[offset + 3])
  );
}
