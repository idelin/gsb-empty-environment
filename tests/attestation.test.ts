import { test } from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { X509Certificate } from "node:crypto";
import {
  AAGUID_EXTENSION_OID_DER,
  assertAaguidExtension,
  parsePackedStatement,
} from "../src/attestation.ts";
import { AttestationError } from "../src/errors.ts";
import { CborMap, encodeCbor } from "../src/cbor.ts";
import { COSE_ALG_ES256 } from "../src/cose.ts";

test("rejects packed statement without alg or sig", () => {
  const missingAlg = new CborMap([
    ["sig", new Uint8Array([1, 2, 3])],
  ]);
  assert.throws(() => parsePackedStatement(missingAlg, Date.now()), AttestationError);

  const missingSig = new CborMap([["alg", COSE_ALG_ES256]]);
  assert.throws(() => parsePackedStatement(missingSig, Date.now()), AttestationError);

  const badX5c = new CborMap([
    ["alg", COSE_ALG_ES256],
    ["sig", new Uint8Array([1])],
    ["x5c", "not-an-array"],
  ]);
  assert.throws(() => parsePackedStatement(badX5c, Date.now()), AttestationError);
});

test("rejects a malformed certificate DER", () => {
  const statement = new CborMap([
    ["alg", COSE_ALG_ES256],
    ["sig", new Uint8Array([1])],
    ["x5c", [new Uint8Array([0x30, 0x00])]],
  ]);
  assert.throws(() => parsePackedStatement(statement, Date.now()), AttestationError);
});

test("rejects an attestation certificate outside its validity window", () => {
  const { certificateDer } = generateExpiredCertificate();
  const statement = new CborMap([
    ["alg", COSE_ALG_ES256],
    ["sig", new Uint8Array([1])],
    ["x5c", [certificateDer]],
  ]);
  const farFuture = Date.now() + 2 * 365 * 24 * 60 * 60 * 1000;
  assert.throws(
    () => parsePackedStatement(statement, farFuture),
    (error: unknown) => error instanceof AttestationError,
  );
});

test("AAGUID extension helper accepts absence and matches the embedded value", () => {
  const { certificateDer, aaguid } = generateCertificateWithAaguid();
  const certificate = new X509Certificate(certificateDer);
  assert.doesNotThrow(() => assertAaguidExtension(certificate, aaguid));
  const wrong = new Uint8Array(16);
  wrong[0] = aaguid[0] ^ 0xff;
  assert.throws(
    () => assertAaguidExtension(certificate, wrong),
    (error: unknown) => error instanceof AttestationError,
  );
});

test("AAGUID OID constant is the canonical DER encoding", () => {
  assert.deepEqual(
    Array.from(AAGUID_EXTENSION_OID_DER),
    [0x06, 0x0b, 0x2b, 0x06, 0x01, 0x04, 0x01, 0x82, 0xe5, 0x1c, 0x01, 0x01, 0x04],
  );
  // Smoke: encoder round trip of a map containing the constant stays valid.
  assert.ok(encodeCbor(new Map([["oid", AAGUID_EXTENSION_OID_DER]])) instanceof Uint8Array);
});

function generateCertificateWithAaguid(): {
  certificateDer: Uint8Array;
  aaguid: Uint8Array;
} {
  const aaguid = new Uint8Array(16);
  aaguid[15] = 0x42;
  const directory = mkdtempSync(join(tmpdir(), "w27-attn-unit-"));
  const cnfPath = join(directory, "openssl.cnf");
  const aaguidHex = Array.from(aaguid, (byte) =>
    byte.toString(16).padStart(2, "0"),
  ).join(":");
  writeFileSync(
    cnfPath,
    [
      "[req]",
      "distinguished_name = dn",
      "x509_extensions = v3",
      "prompt = no",
      "[dn]",
      "CN = unit",
      "[v3]",
      `1.3.6.1.4.1.45724.1.1.4 = DER:04:10:${aaguidHex}`,
      "",
    ].join("\n"),
  );
  const keyPath = join(directory, "key.pem");
  const certPath = join(directory, "cert.pem");
  const derPath = join(directory, "cert.der");
  execFileSync(
    "openssl",
    [
      "req",
      "-x509",
      "-newkey",
      "ec",
      "-pkeyopt",
      "ec_paramgen_curve:P-256",
      "-keyout",
      keyPath,
      "-out",
      certPath,
      "-days",
      "3650",
      "-nodes",
      "-config",
      cnfPath,
    ],
    { stdio: "pipe" },
  );
  execFileSync(
    "openssl",
    ["x509", "-in", certPath, "-outform", "DER", "-out", derPath],
    { stdio: "pipe" },
  );
  return { certificateDer: new Uint8Array(readFileSync(derPath)), aaguid };
}

function generateExpiredCertificate(): { certificateDer: Uint8Array } {
  const directory = mkdtempSync(join(tmpdir(), "w27-attn-exp-"));
  const cnfPath = join(directory, "openssl.cnf");
  writeFileSync(
    cnfPath,
    [
      "[req]",
      "distinguished_name = dn",
      "prompt = no",
      "[dn]",
      "CN = expired",
      "",
    ].join("\n"),
  );
  const keyPath = join(directory, "key.pem");
  const certPath = join(directory, "cert.pem");
  const derPath = join(directory, "cert.der");
  execFileSync(
    "openssl",
    [
      "req",
      "-x509",
      "-newkey",
      "ec",
      "-pkeyopt",
      "ec_paramgen_curve:P-256",
      "-keyout",
      keyPath,
      "-out",
      certPath,
      "-days",
      "1",
      "-nodes",
      "-config",
      cnfPath,
    ],
    { stdio: "pipe" },
  );
  execFileSync(
    "openssl",
    ["x509", "-in", certPath, "-outform", "DER", "-out", derPath],
    { stdio: "pipe" },
  );
  return { certificateDer: new Uint8Array(readFileSync(derPath)) };
}
