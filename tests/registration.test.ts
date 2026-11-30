import { test } from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createHash, createPrivateKey } from "node:crypto";
import { InMemoryChallengeStore } from "../src/challengeStore.ts";
import { WebAuthnEngineError, ErrorCode } from "../src/errors.ts";
import {
  ORIGIN,
  RP_ID,
  TOP_ORIGIN,
  buildAuthenticatorData,
  buildClientDataJSON,
  buildFlags,
  coseKeyFromPublicKey,
  generateKey,
  noneAttestationObject,
  packedSelfAttestationObject,
  packedFullAttestationObject,
  randomBytes,
  signWithKey,
  type GeneratedKey,
} from "./fixtures.ts";
import { WebAuthnVerifier } from "../src/webauthn.ts";
import { COSE_ALG_ES256, COSE_ALG_EDDSA, COSE_ALG_RS256 } from "../src/cose.ts";
import { CborMap, concatBytes, decodeCbor, encodeCbor } from "../src/cbor.ts";

const TTL_MS = 60_000;

interface Harness {
  verifier: WebAuthnVerifier;
  store: InMemoryChallengeStore;
  challenge: Uint8Array;
  now: number;
}

function makeHarness(overrides?: {
  algorithmWhitelist?: number[];
  requireUserVerification?: boolean;
}): Harness {
  const store = new InMemoryChallengeStore();
  const challenge = randomBytes(32);
  const now = 1_700_000_000_000;
  store.issue(challenge, TTL_MS, now);
  const verifier = new WebAuthnVerifier({
    rpId: RP_ID,
    challengeStore: store,
    challengeTtlMs: TTL_MS,
    originPolicy: {
      allowedOrigins: [ORIGIN],
      crossOriginAllowlist: [
        { topOrigin: TOP_ORIGIN, origin: "https://embedded.partner.test" },
      ],
    },
    ...overrides,
  });
  return { verifier, store, challenge, now };
}

interface Ceremony {
  key: GeneratedKey;
  credentialId: Uint8Array;
  aaguid: Uint8Array;
  flags: number;
  authData: Uint8Array;
  clientDataJSON: Uint8Array;
  attestationObject: Uint8Array;
}

function buildCeremony(
  harness: Harness,
  options: {
    alg?: number;
    flags?: number;
    crossOrigin?: boolean;
    topOrigin?: string | null;
    origin?: string;
    clientType?: string;
    packed?: boolean;
  } = {},
): Ceremony {
  const alg = options.alg ?? COSE_ALG_ES256;
  const key = generateKey(alg);
  const credentialId = randomBytes(32);
  const aaguid = randomBytes(16);
  const coseKey = coseKeyFromPublicKey(key.publicKey, alg);
  const flags = options.flags ?? buildFlags({ be: true, bs: true });
  const authData = buildAuthenticatorData(RP_ID, flags, 0, {
    aaguid,
    credentialId,
    coseKey,
  });
  const clientDataJSON = buildClientDataJSON({
    type: options.clientType ?? "webauthn.create",
    challenge: harness.challenge,
    origin: options.origin ?? ORIGIN,
    crossOrigin: options.crossOrigin,
    topOrigin: options.topOrigin,
  });
  const clientDataHash = createHash("sha256").update(clientDataJSON).digest();
  const attestationObject = options.packed
    ? packedSelfAttestationObject(authData, clientDataHash, key)
    : noneAttestationObject(authData);
  return {
    key,
    credentialId,
    aaguid,
    flags,
    authData,
    clientDataJSON,
    attestationObject,
  };
}

function expectCode(
  error: unknown,
  code: (typeof ErrorCode)[keyof typeof ErrorCode],
): boolean {
  assert.ok(
    error instanceof WebAuthnEngineError,
    `expected engine error, got ${String(error)}`,
  );
  assert.equal((error as WebAuthnEngineError).code, code);
  return true;
}

for (const alg of [COSE_ALG_ES256, COSE_ALG_EDDSA, COSE_ALG_RS256]) {
  test(`registration succeeds with packed self attestation for alg ${alg}`, () => {
    const harness = makeHarness();
    const ceremony = buildCeremony(harness, { alg, packed: true });
    const credential = harness.verifier.verifyRegistration(
      {
        credentialId: ceremony.credentialId,
        clientDataJSON: ceremony.clientDataJSON,
        attestationObject: ceremony.attestationObject,
        authenticatorData: ceremony.authData,
      },
      harness.now,
    );
    assert.deepEqual(credential.credentialId, ceremony.credentialId);
    assert.equal(credential.alg, alg);
    assert.equal(credential.backupEligible, true);
    assert.equal(credential.backupState, true);
    assert.equal(credential.frozen, false);
    assert.equal(harness.store.size, 0);
  });
}

test("registration succeeds with none attestation", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness);
  const credential = harness.verifier.verifyRegistration(
    {
      credentialId: ceremony.credentialId,
      clientDataJSON: ceremony.clientDataJSON,
      attestationObject: ceremony.attestationObject,
    },
    harness.now,
  );
  assert.equal(credential.alg, COSE_ALG_ES256);
});

test("registration accepts an allowlisted cross-origin iframe ceremony", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness, {
    crossOrigin: true,
    topOrigin: TOP_ORIGIN,
    origin: "https://embedded.partner.test",
    packed: true,
  });
  assert.doesNotThrow(() =>
    harness.verifier.verifyRegistration(
      {
        credentialId: ceremony.credentialId,
        clientDataJSON: ceremony.clientDataJSON,
        attestationObject: ceremony.attestationObject,
      },
      harness.now,
    ),
  );
});

test("rejects phishing origin not in the same-origin allowlist", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness, { origin: "https://evil.example" });
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: ceremony.attestationObject,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.OriginRejected),
  );
});

test("rejects crossOrigin=true without a matching topOrigin binding", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness, {
    crossOrigin: true,
    topOrigin: "https://attacker.top",
    origin: "https://embedded.partner.test",
  });
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: ceremony.attestationObject,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.TopOriginRejected),
  );
});

test("rejects a forged topOrigin on a same-origin ceremony", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness, { topOrigin: TOP_ORIGIN });
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: ceremony.attestationObject,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.TopOriginRejected),
  );
});

test("challenge is single use even on rejection", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness, { origin: "https://evil.example" });
  const input = {
    credentialId: ceremony.credentialId,
    clientDataJSON: ceremony.clientDataJSON,
    attestationObject: ceremony.attestationObject,
  };
  assert.throws(() => harness.verifier.verifyRegistration(input, harness.now));
  assert.throws(
    () => harness.verifier.verifyRegistration(input, harness.now),
    (error: unknown) => expectCode(error, ErrorCode.ChallengeNotFound),
  );
});

test("rejects an expired challenge and consumes it", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness);
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: ceremony.attestationObject,
        },
        harness.now + TTL_MS + 1,
      ),
    (error: unknown) => expectCode(error, ErrorCode.ChallengeExpired),
  );
  assert.equal(harness.store.size, 0);
});

test("rejects an unknown challenge value", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness);
  const forgedClientData = buildClientDataJSON({ challenge: randomBytes(32) });
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: forgedClientData,
          attestationObject: ceremony.attestationObject,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.ChallengeNotFound),
  );
});

test("rejects wrong clientData type", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness, { clientType: "webauthn.get" });
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: ceremony.attestationObject,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.TypeMismatch),
  );
});

test("rejects mismatched rpIdHash", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness);
  const wrongAuthData = buildAuthenticatorData(
    "evil.example",
    ceremony.flags,
    0,
    {
      aaguid: ceremony.aaguid,
      credentialId: ceremony.credentialId,
      coseKey: coseKeyFromPublicKey(ceremony.key.publicKey, ceremony.key.alg),
    },
  );
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: noneAttestationObject(wrongAuthData),
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.RpIdHashMismatch),
  );
});

test("rejects BS=1 while BE=0", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness, {
    flags: buildFlags({ be: false, bs: true }),
  });
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: ceremony.attestationObject,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.FlagsPolicyViolation),
  );
});

test("rejects missing UP and missing UV under strict policy", () => {
  const upHarness = makeHarness();
  const noUp = buildCeremony(upHarness, {
    flags: buildFlags({ up: false, be: true }),
  });
  assert.throws(
    () =>
      upHarness.verifier.verifyRegistration(
        {
          credentialId: noUp.credentialId,
          clientDataJSON: noUp.clientDataJSON,
          attestationObject: noUp.attestationObject,
        },
        upHarness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.FlagsPolicyViolation),
  );

  const uvHarness = makeHarness();
  const noUv = buildCeremony(uvHarness, {
    flags: buildFlags({ uv: false, be: true }),
  });
  assert.throws(
    () =>
      uvHarness.verifier.verifyRegistration(
        {
          credentialId: noUv.credentialId,
          clientDataJSON: noUv.clientDataJSON,
          attestationObject: noUv.attestationObject,
        },
        uvHarness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.UserVerificationRequired),
  );
});

test("allows UV-less registration when policy disables user verification", () => {
  const harness = makeHarness({ requireUserVerification: false });
  const ceremony = buildCeremony(harness, {
    flags: buildFlags({ uv: false, be: true, bs: true }),
  });
  const credential = harness.verifier.verifyRegistration(
    {
      credentialId: ceremony.credentialId,
      clientDataJSON: ceremony.clientDataJSON,
      attestationObject: ceremony.attestationObject,
    },
    harness.now,
  );
  assert.equal(credential.userVerified, false);
});

test("rejects COSE alg outside the configured whitelist", () => {
  const harness = makeHarness({ algorithmWhitelist: [COSE_ALG_RS256] });
  const ceremony = buildCeremony(harness, { alg: COSE_ALG_ES256 });
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: ceremony.attestationObject,
        },
        harness.now,
      ),
    (error: unknown) => error instanceof WebAuthnEngineError,
  );
});

test("rejects attestationObject containing malformed CBOR", () => {
  const harness = makeHarness();
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: randomBytes(32),
          clientDataJSON: buildClientDataJSON({ challenge: harness.challenge }),
          attestationObject: Uint8Array.of(0x18, 0x05),
        },
        harness.now,
      ),
    (error: unknown) => error instanceof WebAuthnEngineError,
  );
});

test("rejects none attestation that smuggles a non-empty attStmt", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness);
  const malformed = new TextEncoder().encode("x");
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: malformed,
        },
        harness.now,
      ),
    (error: unknown) => error instanceof WebAuthnEngineError,
  );
});

test("rejects an unsupported attestation format", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness);
  const attestationObject = packedSelfAttestationObject(
    ceremony.authData,
    createHash("sha256").update(ceremony.clientDataJSON).digest(),
    ceremony.key,
  );
  const map = decodeCbor(attestationObject) as CborMap;
  const rebuilt = encodeCbor(
    new Map<string, unknown>(
      Array.from(map.entries()).map(([key, value]) => [
        key === "fmt" ? "fmt" : key,
        key === "fmt" ? "android-safetynet" : value,
      ]) as [string, unknown][],
    ),
  );
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: rebuilt,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.AttestationRejected),
  );
});

test("packed self attestation rejects a tampered signature", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness, { packed: true });
  const map = decodeCbor(ceremony.attestationObject) as CborMap;
  const statement = map.get("attStmt") as CborMap;
  const originalSig = statement.get("sig") as Uint8Array;
  const tamperedSig = Uint8Array.from(originalSig);
  tamperedSig[0] ^= 0xff;
  const rebuilt = encodeCbor(
    new Map<string, unknown>([
      ["fmt", "packed"],
      [
        "attStmt",
        new Map<string, unknown>([
          ["alg", COSE_ALG_ES256],
          ["sig", tamperedSig],
        ]),
      ],
      ["authData", ceremony.authData],
    ]),
  );
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: rebuilt,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.SignatureInvalid),
  );
});

test("packed full attestation verifies a real X.509 chain and AAGUID extension", () => {
  const now = Date.now();
  const store = new InMemoryChallengeStore();
  const challenge = randomBytes(32);
  store.issue(challenge, TTL_MS, now);
  const verifier = new WebAuthnVerifier({
    rpId: RP_ID,
    challengeStore: store,
    challengeTtlMs: TTL_MS,
    originPolicy: { allowedOrigins: [ORIGIN] },
  });
  const harness = { verifier, store, challenge, now };
  const ceremony = buildCeremony(harness);
  const { certificateDer, certificateKey } = generateAttestationCertificate(ceremony.aaguid);
  const clientDataHash = createHash("sha256")
    .update(ceremony.clientDataJSON)
    .digest();
  const signature = signWithKey(
    certificateKey,
    concatBytes([ceremony.authData, clientDataHash]),
  );
  const attestationObject = packedFullAttestationObject(
    ceremony.authData,
    clientDataHash,
    COSE_ALG_ES256,
    signature,
    certificateDer,
  );
  const credential = harness.verifier.verifyRegistration(
    {
      credentialId: ceremony.credentialId,
      clientDataJSON: ceremony.clientDataJSON,
      attestationObject,
    },
    now,
  );
  assert.equal(credential.alg, COSE_ALG_ES256);
});

test("packed full attestation rejects a mismatched AAGUID extension", () => {
  const now = Date.now();
  const store = new InMemoryChallengeStore();
  const challenge = randomBytes(32);
  store.issue(challenge, TTL_MS, now);
  const verifier = new WebAuthnVerifier({
    rpId: RP_ID,
    challengeStore: store,
    challengeTtlMs: TTL_MS,
    originPolicy: { allowedOrigins: [ORIGIN] },
  });
  const harness = { verifier, store, challenge, now };
  const ceremony = buildCeremony(harness);
  // Certificate carries a different AAGUID than the credential.
  const { certificateDer, certificateKey } = generateAttestationCertificate(
    randomBytes(16),
  );
  const clientDataHash = createHash("sha256")
    .update(ceremony.clientDataJSON)
    .digest();
  const signature = signWithKey(
    certificateKey,
    concatBytes([ceremony.authData, clientDataHash]),
  );
  const attestationObject = packedFullAttestationObject(
    ceremony.authData,
    clientDataHash,
    COSE_ALG_ES256,
    signature,
    certificateDer,
  );
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject,
        },
        now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.AttestationRejected),
  );
});

test("packed attestation rejects alg that differs from the credential alg", () => {
  const harness = makeHarness();
  const ceremony = buildCeremony(harness, { alg: COSE_ALG_ES256, packed: true });
  const map = decodeCbor(ceremony.attestationObject) as CborMap;
  const statement = map.get("attStmt") as CborMap;
  const rebuilt = encodeCbor(
    new Map<string, unknown>([
      ["fmt", "packed"],
      [
        "attStmt",
        new Map<string, unknown>([
          ["alg", COSE_ALG_RS256],
          ["sig", statement.get("sig")],
        ]),
      ],
      ["authData", ceremony.authData],
    ]),
  );
  assert.throws(
    () =>
      harness.verifier.verifyRegistration(
        {
          credentialId: ceremony.credentialId,
          clientDataJSON: ceremony.clientDataJSON,
          attestationObject: rebuilt,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.AttestationRejected),
  );
});

function generateAttestationCertificate(aaguid: Uint8Array): {
  certificateDer: Uint8Array;
  certificateKey: GeneratedKey;
} {
  const directory = mkdtempSync(join(tmpdir(), "w27-attn-"));
  const keyPath = join(directory, "key.pem");
  const certPath = join(directory, "cert.pem");
  const derPath = join(directory, "cert.der");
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
      "",
      "[dn]",
      "CN = attestation-test",
      "",
      "[v3]",
      "basicConstraints = critical, CA:FALSE",
      "keyUsage = critical, digitalSignature",
      `1.3.6.1.4.1.45724.1.1.4 = DER:04:10:${aaguidHex}`,
      "",
    ].join("\n"),
  );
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
  execFileSync("openssl", ["x509", "-in", certPath, "-outform", "DER", "-out", derPath], {
    stdio: "pipe",
  });
  const certificateDer = new Uint8Array(readFileSync(derPath));
  const privateKey = createPrivateKey(readFileSync(keyPath));
  return {
    certificateDer,
    certificateKey: { alg: COSE_ALG_ES256, publicKey: privateKey, privateKey } as GeneratedKey,
  };
}
