import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { encodeCbor, concatBytes } from "../src/cbor.ts";
import {
  FLAG_AT,
  FLAG_BE,
  FLAG_BS,
  FLAG_ED,
  FLAG_UP,
  FLAG_UV,
  expectedRpIdHash,
  parseAuthenticatorData,
} from "../src/authenticatorData.ts";
import { AuthenticatorDataError } from "../src/errors.ts";
import {
  RP_ID,
  buildAuthenticatorData,
  buildFlags,
  coseKeyFromPublicKey,
  generateKey,
  randomBytes,
} from "./fixtures.ts";

function expectAuthDataError(bytes: Uint8Array): void {
  assert.throws(
    () => parseAuthenticatorData(bytes),
    (error: unknown) => error instanceof AuthenticatorDataError,
  );
}

test("parses minimal authenticator data without attestation or extensions", () => {
  const flags = FLAG_UP | FLAG_UV;
  const raw = buildAuthenticatorData(RP_ID, flags, 7, null);
  const parsed = parseAuthenticatorData(raw);
  assert.deepEqual(parsed.rpIdHash, expectedRpIdHash(RP_ID));
  assert.equal(parsed.flags, flags);
  assert.equal(parsed.up, true);
  assert.equal(parsed.uv, true);
  assert.equal(parsed.be, false);
  assert.equal(parsed.bs, false);
  assert.equal(parsed.at, false);
  assert.equal(parsed.ed, false);
  assert.equal(parsed.signCount, 7);
  assert.equal(parsed.attestedCredentialData, null);
  assert.equal(parsed.extensions, null);
});

test("parses attested credential data with a real COSE key", () => {
  const key = generateKey(-7);
  const credentialId = randomBytes(32);
  const aaguid = randomBytes(16);
  const coseKey = coseKeyFromPublicKey(key.publicKey, -7);
  const raw = buildAuthenticatorData(
    RP_ID,
    buildFlags({ be: true, bs: true }),
    0,
    { aaguid, credentialId, coseKey },
  );
  const parsed = parseAuthenticatorData(raw);
  assert.equal(parsed.at, true);
  assert.equal(parsed.be, true);
  assert.equal(parsed.bs, true);
  assert.deepEqual(parsed.attestedCredentialData?.aaguid, aaguid);
  assert.deepEqual(parsed.attestedCredentialData?.credentialId, credentialId);
  assert.deepEqual(parsed.attestedCredentialData?.credentialPublicKey, coseKey);
});

test("parses CBOR extension data", () => {
  const extensions = new Map<string, string>([["credProps", "x"]]);
  const raw = buildAuthenticatorData(RP_ID, FLAG_UP | FLAG_ED, 1, null, extensions);
  const parsed = parseAuthenticatorData(raw);
  assert.equal(parsed.ed, true);
  assert.equal(parsed.extensions?.get("credProps"), "x");
});

test("rejects reserved flag bits 1 and 5", () => {
  expectAuthDataError(buildAuthenticatorData(RP_ID, FLAG_UP | 0x02, 0, null));
  expectAuthDataError(buildAuthenticatorData(RP_ID, FLAG_UP | 0x20, 0, null));
});

test("rejects truncated authenticator data", () => {
  expectAuthDataError(new Uint8Array(36));
  expectAuthDataError(new Uint8Array(0));
});

test("rejects truncated attested credential data", () => {
  const header = concatBytes([
    expectedRpIdHash(RP_ID),
    Uint8Array.of(FLAG_UP | FLAG_AT),
    new Uint8Array(4),
  ]);
  expectAuthDataError(concatBytes([header, new Uint8Array(10)]));
});

test("rejects a non-CBOR credential public key", () => {
  const header = concatBytes([
    expectedRpIdHash(RP_ID),
    Uint8Array.of(FLAG_UP | FLAG_AT),
    new Uint8Array(4),
    randomBytes(16),
    Uint8Array.of(0x00, 0x03),
    randomBytes(3),
  ]);
  expectAuthDataError(concatBytes([header, Uint8Array.of(0x18, 0x05)]));
});

test("rejects ED flag without extension bytes and malformed extensions", () => {
  const noExtensions = concatBytes([
    expectedRpIdHash(RP_ID),
    Uint8Array.of(FLAG_UP | FLAG_ED),
    new Uint8Array(4),
  ]);
  expectAuthDataError(noExtensions);

  const badExtensions = concatBytes([
    expectedRpIdHash(RP_ID),
    Uint8Array.of(FLAG_UP | FLAG_ED),
    new Uint8Array(4),
    Uint8Array.of(0x9f, 0xff),
  ]);
  expectAuthDataError(badExtensions);
});

test("rejects trailing bytes after a complete structure", () => {
  const valid = buildAuthenticatorData(RP_ID, FLAG_UP, 0, null);
  expectAuthDataError(concatBytes([valid, Uint8Array.of(0x00)]));
});

test("signCount is read as a big-endian uint32", () => {
  const raw = buildAuthenticatorData(RP_ID, FLAG_UP, 0xffffff, null);
  assert.equal(parseAuthenticatorData(raw).signCount, 16777215);
});
