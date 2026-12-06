#!/usr/bin/env node
// Independent RFC 5272 CMC fixture generator for cmc_verify tests.
//
// This script is deliberately written with its own minimal DER builder and
// uses Node's crypto (OpenSSL) for SHA-256/HMAC-SHA-256 and a real P-256
// CSR signature, so the generated fixtures act as an independent oracle for
// the C++ library's DER decoder and HMAC implementation.
//
// Run: node scripts/gen_fixtures.mjs
// Output: tests/fixtures/*.der and tests/fixtures/fixture_vectors.hpp

import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(__dirname, "..");
const fixDir = path.join(root, "tests", "fixtures");
fs.mkdirSync(fixDir, { recursive: true });

// Fixed P-256 PKCS#8 private key (generated once; keeps fixtures stable).
const FIXED_PKCS8_HEX =
  "308187020100301306072a8648ce3d020106082a8648ce3d030107046d306b0201010420" +
  "241c484ee91b3722bc31438d4b022e41cd1733980e3951a317afe71eed12315ba14403" +
  "4200040589e0dbd8b273357f137abd1e42ef321ab5082fc22608fa9c8f12c165d1b5eb" +
  "6ed2c4d78c0ff3895115077313eb98cbaa5073d6f330d4dd4ad2ba2a3b33807b";

const SECRET = "cmc-fixture-shared-secret-2026";
const TXN = 1000000042n;

// ---------- minimal strict DER builder ----------
function derLength(length) {
  if (length < 0x80) return Buffer.from([length]);
  const body = [];
  let value = length;
  while (value > 0) {
    body.unshift(value & 0xff);
    value >>= 8;
  }
  return Buffer.from([0x80 | body.length, ...body]);
}

function tlv(tag, content) {
  return Buffer.concat([Buffer.from([tag]), derLength(content.length), content]);
}
const seq = (...items) => tlv(0x30, Buffer.concat(items));
const setOf = (...items) => tlv(0x31, Buffer.concat(items));
const octetString = (value) => tlv(0x04, value);
const nullTlv = () => Buffer.from([0x05, 0x00]);

function oid(dotted) {
  const arcs = dotted.split(".").map((part) => Number(part));
  const bytes = [40 * arcs[0] + arcs[1]];
  for (const arc of arcs.slice(2)) {
    const stack = [];
    let value = arc;
    do {
      stack.push(value & 0x7f);
      value >>= 7;
    } while (value > 0);
    stack.reverse();
    stack.forEach((octet, index) => {
      bytes.push(index < stack.length - 1 ? octet | 0x80 : octet);
    });
  }
  return tlv(0x06, Buffer.from(bytes));
}

function integer(value) {
  let hex = value.toString(16);
  if (hex.length % 2 === 1) hex = "0" + hex;
  let body = Buffer.from(hex, "hex");
  if (body[0] & 0x80) body = Buffer.concat([Buffer.from([0x00]), body]);
  return tlv(0x02, body);
}

const utf8String = (text) => tlv(0x0c, Buffer.from(text, "utf8"));

function algorithmIdentifier(oidValue, withNull = false) {
  return seq(oid(oidValue), ...(withNull ? [nullTlv()] : []));
}

function attribute(oidValue, valueTlv) {
  return seq(oid(oidValue), setOf(valueTlv));
}

function deterministicBytes(length, seed) {
  return Buffer.from(Array.from({ length }, (_, i) => (seed + i * 7) & 0xff));
}

// ---------- crypto oracle ----------
const sha256 = (data) => crypto.createHash("sha256").update(data).digest();
const hmacSha256 = (key, data) =>
  crypto.createHmac("sha256", key).update(data).digest();

const macKey = sha256(Buffer.from(SECRET, "utf8"));

const privateKey = crypto.createPrivateKey({
  key: Buffer.from(FIXED_PKCS8_HEX, "hex"),
  format: "der",
  type: "pkcs8",
});
const publicKey = crypto.createPublicKey(privateKey);
const spki = publicKey.export({ type: "spki", format: "der" });

const senderNonce = deterministicBytes(32, 0x11);
const raSenderNonce = deterministicBytes(32, 0x99);
const popRandom = Buffer.from(Array.from({ length: 32 }, (_, i) => 0x40 + i));

const sha256Alg = algorithmIdentifier("2.16.840.1.101.3.4.2.1");
const hmacSha256Alg = algorithmIdentifier("1.2.840.113549.2.9");
const ecdsaSha256Alg = algorithmIdentifier("1.2.840.10045.4.3.2");

// ---------- PKCS#10 CSR (real P-256 signature) ----------
const cnName = seq(
  setOf(seq(oid("2.5.4.3"), utf8String("cmc-fixture-client"))),
);

function buildCsrContent() {
  const cri = seq(
    integer(0n), // version v1
    cnName,
    spki,
    tlv(0xa0, Buffer.alloc(0)), // attributes [0] IMPLICIT empty
  );
  const signature = crypto.sign("SHA256", cri, privateKey);
  const signatureBitString = tlv(
    0x03,
    Buffer.concat([Buffer.from([0x00]), signature]),
  );
  return Buffer.concat([cri, ecdsaSha256Alg, signatureBitString]);
}

const csrContent = buildCsrContent();
// RFC 5272 tcr [0] IMPLICIT: context tag replaces the CSR SEQUENCE tag.
const tcrElement = tlv(0xa0, csrContent);
const reqSequence = seq(tcrElement);

// ---------- controls ----------
const transactionControl = (txn = TXN) =>
  attribute("1.3.6.1.5.5.7.7.5", integer(txn));
const senderNonceControl = attribute(
  "1.3.6.1.5.5.7.7.6",
  octetString(senderNonce),
);
const recipientNonceControl = (nonce) =>
  attribute("1.3.6.1.5.5.7.7.7", octetString(nonce));
const raSenderNonceControl = attribute(
  "1.3.6.1.5.5.7.7.6",
  octetString(raSenderNonce),
);
const regInfoControl = attribute(
  "1.3.6.1.5.5.7.7.18",
  octetString(Buffer.from("registration-info=cmc-fixture", "utf8")),
);
const popRandomControl = attribute(
  "1.3.6.1.5.5.7.7.22",
  octetString(popRandom),
);

const identityProof = hmacSha256(macKey, reqSequence);
const identityProofControl = (proof) =>
  attribute(
    "1.3.6.1.5.5.7.7.34",
    seq(sha256Alg, hmacSha256Alg, octetString(proof)),
  );

const popWitness = hmacSha256(
  macKey,
  Buffer.concat([popRandom, spki]),
);
const popWitnessControl = (witness) =>
  attribute(
    "1.3.6.1.5.5.7.7.33",
    seq(sha256Alg, hmacSha256Alg, octetString(witness)),
  );

function buildRequest({ badProof = false, badWitness = false, duplicateTxn = false } = {}) {
  const proof = badProof
    ? Buffer.from(identityProof.map((b, i) => (i === 0 ? b ^ 0xff : b)))
    : identityProof;
  const witness = badWitness ? Buffer.alloc(32, 0x00) : popWitness;
  const controls = [
    transactionControl(),
    ...(duplicateTxn ? [transactionControl()] : []),
    senderNonceControl,
    regInfoControl,
    identityProofControl(proof),
    popRandomControl,
    popWitnessControl(witness),
  ];
  const controlSequence = seq(...controls);
  return seq(controlSequence, reqSequence, seq()); // empty certSequence
}

function buildResponse() {
  const controls = [
    transactionControl(),
    recipientNonceControl(senderNonce), // echo of request senderNonce
    raSenderNonceControl,
  ];
  return seq(seq(...controls), seq(), seq()); // PKIResponse 3 fields
}

function buildCmsSignedData(cmcContent) {
  const eContent = octetString(cmcContent);
  const encapContentInfo = seq(
    oid("1.3.6.1.5.5.7.12.2"), // id-cct-PKIData
    tlv(0xa0, eContent),
  );
  const signedData = seq(
    integer(1n),
    seq(), // digestAlgorithms
    encapContentInfo,
    seq(), // signerInfos
  );
  return seq(
    oid("1.2.840.113549.1.7.2"), // id-signedData
    tlv(0xa0, signedData),
  );
}

// ---------- write artifacts ----------
const write = (name, data) => {
  fs.writeFileSync(path.join(fixDir, name), data);
  console.log(`wrote tests/fixtures/${name} (${data.length} bytes)`);
};

const requestValid = buildRequest();
write("request_valid.der", requestValid);
write("response_valid.der", buildResponse());
write("request_tamper_proof.der", buildRequest({ badProof: true }));
write("request_tamper_witness.der", buildRequest({ badWitness: true }));
write("request_dup_control.der", buildRequest({ duplicateTxn: true }));
write("malformed_indefinite.der", Buffer.from([0x30, 0x80, 0x02, 0x01, 0x01, 0x00, 0x00]));
write("malformed_oob.der", Buffer.from([0x30, 0x82, 0xff, 0xff, 0x02, 0x01, 0x01]));
write("cms_signed_request.der", buildCmsSignedData(requestValid));
fs.writeFileSync(path.join(fixDir, "fixture_key.txt"), SECRET + "\n");

const header = `// AUTO-GENERATED by scripts/gen_fixtures.mjs — do not edit by hand.
#pragma once

namespace cmc_fixture {

inline constexpr const char* kSecret = "${SECRET}";
inline constexpr unsigned long long kTransactionId = ${TXN.toString()};
inline constexpr const char* kSenderNonceHex = "${senderNonce.toString("hex")}";
inline constexpr const char* kRecipientNonceHex = "${senderNonce.toString("hex")}";
inline constexpr const char* kRaSenderNonceHex = "${raSenderNonce.toString("hex")}";
inline constexpr const char* kPopRandomHex = "${popRandom.toString("hex")}";
inline constexpr const char* kSpkiHex = "${spki.toString("hex")}";
inline constexpr const char* kIdentityProofHex = "${identityProof.toString("hex")}";
inline constexpr const char* kPopWitnessHex = "${popWitness.toString("hex")}";
inline constexpr const char* kDerivedKeyHex = "${macKey.toString("hex")}";

}  // namespace cmc_fixture
`;
fs.writeFileSync(path.join(fixDir, "fixture_vectors.hpp"), header);
console.log("wrote tests/fixtures/fixture_vectors.hpp");
console.log("identityProof =", identityProof.toString("hex"));
console.log("popWitness     =", popWitness.toString("hex"));
