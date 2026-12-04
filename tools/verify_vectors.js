// Verify the checked-in DH vectors in tests/reference_vectors.hpp using
// Node/OpenSSL: recompute g^priv and the shared secret from the captured
// keys and compare with the emitted public/shared hex.
"use strict";
const crypto = require("crypto");
const fs = require("fs");
const path = require("path");

const hdr = fs.readFileSync(
  path.join(__dirname, "..", "tests", "reference_vectors.hpp"), "utf8");
const block = hdr.split("inline const DhVector kDhVectors[] = {")[1]
                  .split("};")[0];
const entries = block.split("{" ).slice(1).map((e) => {
  const hexes = [...e.matchAll(/"([0-9a-f]+)"/g)].map((m) => m[1]);
  // order: prime, generator, priv_a, priv_b, pub_a, pub_b, shared
  return hexes;
});

let bad = 0;
entries.forEach((h, i) => {
  const [primeHex, genHex, privAHex, privBHex, pubAHex, pubBHex, sharedHex] = h;
  const prime = Buffer.from(primeHex, "hex");
  const gen = Buffer.from(genHex, "hex");
  const dA = crypto.createDiffieHellman(prime, gen);
  dA.setPrivateKey(Buffer.from(privAHex, "hex"));
  const pubA_re = dA.computeSecret(gen); // g^privA (peer = generator)
  const dB = crypto.createDiffieHellman(prime, gen);
  dB.setPrivateKey(Buffer.from(privBHex, "hex"));
  const pubB_re = dB.computeSecret(gen);
  const shared_re = dA.computeSecret(Buffer.from(pubBHex, "hex"));
  const fixed = (b, n) => {
    const out = Buffer.alloc(n);
    b.copy(out, n - b.length);
    return out.toString("hex");
  };
  const bytes = prime.length;
  const okA = pubA_re.toString("hex") === pubAHex ||
              fixed(pubA_re, bytes) === pubAHex;
  const okB = pubB_re.toString("hex") === pubBHex ||
              fixed(pubB_re, bytes) === pubBHex;
  const okS = fixed(shared_re, bytes) === sharedHex;
  console.log(`group ${i + 1}: pubA=${okA} pubB=${okB} shared=${okS}`);
  if (!okA || !okB || !okS) bad++;
});
console.log(bad ? `INCONSISTENT: ${bad}` : "all vectors internally consistent");
process.exit(bad ? 1 : 0);
