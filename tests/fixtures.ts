import {
  createHash,
  generateKeyPairSync,
  sign as cryptoSign,
  type KeyObject,
} from "node:crypto";
import { encodeCbor, concatBytes, type CborEncodable } from "../src/cbor.ts";
import { base64urlDecode, base64urlEncode } from "../src/encoding.ts";
import {
  FLAG_UP,
  FLAG_UV,
  FLAG_BE,
  FLAG_BS,
  FLAG_AT,
  FLAG_ED,
} from "../src/authenticatorData.ts";
import {
  COSE_ALG_ES256,
  COSE_ALG_EDDSA,
  COSE_ALG_RS256,
} from "../src/cose.ts";
import { CLIENT_DATA_CREATE } from "../src/clientData.ts";

export const RP_ID = "login.example.com";
export const ORIGIN = "https://login.example.com";
export const TOP_ORIGIN = "https://shop.example.org";

export interface GeneratedKey {
  readonly alg: number;
  readonly publicKey: KeyObject;
  readonly privateKey: KeyObject;
}

export function generateKey(alg: number): GeneratedKey {
  switch (alg) {
    case COSE_ALG_ES256: {
      const pair = generateKeyPairSync("ec", { namedCurve: "P-256" });
      return { alg, publicKey: pair.publicKey, privateKey: pair.privateKey };
    }
    case COSE_ALG_EDDSA: {
      const pair = generateKeyPairSync("ed25519");
      return { alg, publicKey: pair.publicKey, privateKey: pair.privateKey };
    }
    case COSE_ALG_RS256: {
      const pair = generateKeyPairSync("rsa", { modulusLength: 2048 });
      return { alg, publicKey: pair.publicKey, privateKey: pair.privateKey };
    }
    default:
      throw new Error(`unsupported test alg ${alg}`);
  }
}

/** Serialize a node:crypto public KeyObject into a deterministic COSE_Key. */
export function coseKeyFromPublicKey(key: KeyObject, alg: number): Uint8Array {
  const jwk = key.export({ format: "jwk" }) as Record<string, string>;
  const entries = new Map<number, CborEncodable>();
  switch (alg) {
    case COSE_ALG_ES256:
      entries.set(1, 2);
      entries.set(3, COSE_ALG_ES256);
      entries.set(-1, 1);
      entries.set(-2, base64urlDecode(jwk.x));
      entries.set(-3, base64urlDecode(jwk.y));
      break;
    case COSE_ALG_EDDSA:
      entries.set(1, 1);
      entries.set(3, COSE_ALG_EDDSA);
      entries.set(-1, 6);
      entries.set(-2, base64urlDecode(jwk.x));
      break;
    case COSE_ALG_RS256:
      entries.set(1, 3);
      entries.set(3, COSE_ALG_RS256);
      entries.set(-1, base64urlDecode(jwk.n));
      entries.set(-2, base64urlDecode(jwk.e));
      break;
    default:
      throw new Error(`unsupported test alg ${alg}`);
  }
  return encodeCbor(mapFromEntries(entries));
}

function mapFromEntries(entries: Map<number, CborEncodable>): CborEncodable {
  return new Map(Array.from(entries.entries()) as [CborEncodable, CborEncodable][]);
}

export interface AuthDataFlags {
  up?: boolean;
  uv?: boolean;
  be?: boolean;
  bs?: boolean;
  at?: boolean;
  ed?: boolean;
  raw?: number;
}

export function buildFlags(flags: AuthDataFlags = {}): number {
  if (flags.raw !== undefined) {
    return flags.raw;
  }
  let value = 0;
  if (flags.up ?? true) value |= FLAG_UP;
  if (flags.uv ?? true) value |= FLAG_UV;
  if (flags.be ?? false) value |= FLAG_BE;
  if (flags.bs ?? false) value |= FLAG_BS;
  if (flags.at ?? true) value |= FLAG_AT;
  if (flags.ed ?? false) value |= FLAG_ED;
  return value;
}

export interface AuthenticatorParts {
  aaguid: Uint8Array;
  credentialId: Uint8Array;
  coseKey: Uint8Array;
}

export function buildAuthenticatorData(
  rpId: string,
  flags: number,
  signCount: number,
  parts: AuthenticatorParts | null,
  extensions: CborEncodable | null = null,
): Uint8Array {
  const rpIdHash = createHash("sha256").update(rpId, "utf8").digest();
  const counter = new Uint8Array(4);
  new DataView(counter.buffer).setUint32(0, signCount >>> 0);
  let output = concatBytes([rpIdHash, Uint8Array.of(flags), counter]);
  if (parts !== null) {
    const idLength = new Uint8Array(2);
    new DataView(idLength.buffer).setUint16(0, parts.credentialId.length);
    output = concatBytes([
      output,
      parts.aaguid,
      idLength,
      parts.credentialId,
      parts.coseKey,
    ]);
  }
  if (extensions !== null) {
    output = concatBytes([output, encodeCbor(extensions)]);
  }
  return output;
}

export interface ClientDataOptions {
  type?: string;
  challenge: Uint8Array;
  origin?: string;
  crossOrigin?: boolean;
  topOrigin?: string | null;
  extra?: Record<string, unknown>;
  rawOverride?: Uint8Array;
}

export function buildClientDataJSON(options: ClientDataOptions): Uint8Array {
  if (options.rawOverride !== undefined) {
    return options.rawOverride;
  }
  const record: Record<string, unknown> = {
    type: options.type ?? CLIENT_DATA_CREATE,
    challenge: base64urlEncode(options.challenge),
    origin: options.origin ?? ORIGIN,
  };
  if (options.crossOrigin !== undefined) {
    record.crossOrigin = options.crossOrigin;
  }
  if (options.topOrigin !== undefined && options.topOrigin !== null) {
    record.topOrigin = options.topOrigin;
  }
  if (options.extra !== undefined) {
    Object.assign(record, options.extra);
  }
  return new TextEncoder().encode(JSON.stringify(record));
}

export function randomBytes(length: number): Uint8Array {
  const output = new Uint8Array(length);
  crypto.getRandomValues(output);
  return output;
}

/** Sign with a generated private key; ES256 returns IEEE P-1363 raw bytes. */
export function signWithKey(
  key: GeneratedKey,
  data: Uint8Array,
): Uint8Array {
  switch (key.alg) {
    case COSE_ALG_ES256: {
      const der = cryptoSign("sha256", data, key.privateKey);
      return derToRawEcdsa(der);
    }
    case COSE_ALG_EDDSA:
      return new Uint8Array(cryptoSign(null, data, key.privateKey));
    case COSE_ALG_RS256:
      return new Uint8Array(cryptoSign("sha256", data, key.privateKey));
    default:
      throw new Error(`unsupported test alg ${key.alg}`);
  }
}

function derToRawEcdsa(der: Uint8Array): Uint8Array {
  let offset = 2;
  const rLength = der[offset + 1];
  const r = der.subarray(offset + 2, offset + 2 + rLength);
  offset += 2 + rLength;
  const sLength = der[offset + 1];
  const s = der.subarray(offset + 2, offset + 2 + sLength);
  const raw = new Uint8Array(64);
  raw.set(r.subarray(Math.max(0, r.length - 32)), r.length >= 32 ? 0 : 32 - r.length);
  raw.set(s.subarray(Math.max(0, s.length - 32)), 32 + (s.length >= 32 ? 0 : 32 - s.length));
  return raw;
}

export function noneAttestationObject(authData: Uint8Array): Uint8Array {
  return encodeCbor(
    new Map<string, CborEncodable>([
      ["fmt", "none"],
      ["attStmt", new Map()],
      ["authData", authData],
    ]),
  );
}

export function packedSelfAttestationObject(
  authData: Uint8Array,
  clientDataHash: Uint8Array,
  key: GeneratedKey,
): Uint8Array {
  const signature = signWithKey(key, concatBytes([authData, clientDataHash]));
  return encodeCbor(
    new Map<string, CborEncodable>([
      ["fmt", "packed"],
      [
        "attStmt",
        new Map<string, CborEncodable>([
          ["alg", key.alg],
          ["sig", signature],
        ]),
      ],
      ["authData", authData],
    ]),
  );
}

export function packedFullAttestationObject(
  authData: Uint8Array,
  clientDataHash: Uint8Array,
  alg: number,
  signature: Uint8Array,
  certificateDer: Uint8Array,
): Uint8Array {
  return encodeCbor(
    new Map<string, CborEncodable>([
      ["fmt", "packed"],
      [
        "attStmt",
        new Map<string, CborEncodable>([
          ["alg", alg],
          ["sig", signature],
          ["x5c", [certificateDer]],
        ]),
      ],
      ["authData", authData],
    ]),
  );
}
