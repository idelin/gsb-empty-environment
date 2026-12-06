#!/usr/bin/env node
// Independent oracle verifier for tools/interop_emit.cpp output.
// Re-derives HKDF keys, rebuilds the AAD and confirmation message from the
// protocol specification, and opens the AES-128-GCM block with Node crypto.

const crypto = require("crypto");
const fs = require("fs");

const v = JSON.parse(fs.readFileSync(0, "utf8"));
const hex = (s) => Buffer.from(s, "hex");
const be16 = (n) => Buffer.from([(n >> 8) & 0xff, n & 0xff]);
const be64 = (n) => {
  const b = Buffer.alloc(8);
  b.writeBigUInt64BE(BigInt(n));
  return b;
};
const lenStr = (s) => Buffer.concat([be16(Buffer.byteLength(s)), Buffer.from(s, "utf8")]);
const hmac = (key, msg) => crypto.createHmac("sha256", key).update(msg).digest();

let failures = 0;
function check(name, cond, extra = "") {
  if (cond) {
    console.log(`  ok   ${name}`);
  } else {
    failures++;
    console.log(`  FAIL ${name} ${extra}`);
  }
}

// 1) HKDF-Extract with salt = rA || rB.
const salt = Buffer.concat([hex(v.r_a), hex(v.r_b)]);
const prk = hmac(salt, hex(v.shared_key));

// 2) HKDF-Expand for the R2I direction info label (direction byte = 2).
const dirInfo = Buffer.concat([
  Buffer.from("GSB-AUTH/KDF-DIR/V1", "ascii"),
  Buffer.from([2]),
  lenStr(v.id_a),
  lenStr(v.id_b),
]);
function hkdfExpand(prk, info, length) {
  let out = Buffer.alloc(0);
  let prev = Buffer.alloc(0);
  let counter = 1;
  while (out.length < length) {
    const t = hmac(prk, Buffer.concat([prev, info, Buffer.from([counter])]));
    out = Buffer.concat([out, t]);
    prev = t;
    counter++;
  }
  return out.subarray(0, length);
}
const okm = hkdfExpand(prk, dirInfo, 60);
check("KDF enc key matches C++", okm.subarray(0, 16).equals(hex(v.k_enc)),
      `node=${okm.subarray(0, 16).toString("hex")} cpp=${v.k_enc}`);
check("KDF mac key matches C++", okm.subarray(16, 48).equals(hex(v.k_mac)));
check("KDF gcm iv matches C++", okm.subarray(48, 60).equals(hex(v.gcm_iv)));

// 3) Rebuild the canonical AAD exactly per frames.cpp buildAad().
const aad = Buffer.concat([
  Buffer.from("GSB-AUTH-AAD/V1", "ascii"),
  Buffer.from([1, 2, 2, 0]),            // version, stage=Respond, dir=R2I, flags
  be64(v.timestamp_ms),
  lenStr(v.id_a),
  lenStr(v.id_b),
  hex(v.r_a),
  hex(v.r_b),
]);
check("AAD layout matches C++", aad.equals(hex(v.aad)),
      `node=${aad.toString("hex")}\n cpp=${v.aad}`);

// 4) Open the sealed block with Node AES-128-GCM (standard tag verification).
const sealed = hex(v.sealed);
const ct = sealed.subarray(0, sealed.length - 16);
const tag = sealed.subarray(sealed.length - 16);
const decipher = crypto.createDecipheriv("aes-128-gcm", hex(v.k_enc), hex(v.gcm_iv));
decipher.setAAD(aad);
decipher.setAuthTag(tag);
let plain;
try {
  plain = Buffer.concat([decipher.update(ct), decipher.final()]);
  check("Node AES-128-GCM opens C++ sealed block", plain.equals(hex(v.plaintext)));
} catch (err) {
  check("Node AES-128-GCM opens C++ sealed block", false, err.message);
  process.exit(1);
}

// 5) Parse the fixed inner payload and verify the key-confirmation tag.
check("inner payload length is 102", plain.length === 102);
check("inner magic GSP1", plain.subarray(0, 4).toString("ascii") === "GSP1");
check("inner version", plain[4] === 1);
check("inner direction R2I", plain[5] === 2);
const targetField = plain.subarray(6, 54);
const nul = targetField.indexOf(0);
const target = targetField.subarray(0, nul).toString("utf8");
check("inner target id", target === v.id_a, `target=${target}`);
check("inner target padding canonical",
      targetField.subarray(nul).every((b) => b === 0));
check("inner r_a", plain.subarray(54, 70).equals(hex(v.r_a)));
check("inner r_b", plain.subarray(70, 86).equals(hex(v.r_b)));
const confirm = plain.subarray(86, 102);
const confirmMsg = Buffer.concat([
  Buffer.from("GSB-AUTH/CONFIRM/V1", "ascii"),
  Buffer.from([2]),
  lenStr(target),
  lenStr(v.id_a),
  lenStr(v.id_b),
  hex(v.r_a),
  hex(v.r_b),
]);
const expectedConfirm = hmac(hex(v.k_mac), confirmMsg).subarray(0, 16);
check("key-confirmation tag valid under independent HMAC",
      confirm.equals(expectedConfirm),
      `got=${confirm.toString("hex")} exp=${expectedConfirm.toString("hex")}`);

// 6) The fixed wire frame is exactly 266 bytes with the GSBF magic and the
//    sealed block at offset 148.
const wire = hex(v.wire_fixed);
check("fixed wire size 266", wire.length === 266, `len=${wire.length}`);
check("fixed wire magic GSBF", wire.subarray(0, 4).toString("ascii") === "GSBF");
check("wire sealed region equals sealed blob",
      wire.subarray(148, 266).equals(sealed));

if (failures === 0) {
  console.log("INTEROP OK: C++ protocol vector verified by Node crypto oracle");
  process.exit(0);
}
console.log(`INTEROP FAILURES: ${failures}`);
process.exit(1);
