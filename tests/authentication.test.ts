import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { InMemoryChallengeStore } from "../src/challengeStore.ts";
import {
  CloneDetectedError,
  CredentialFrozenError,
  ErrorCode,
  WebAuthnEngineError,
} from "../src/errors.ts";
import {
  ORIGIN,
  RP_ID,
  TOP_ORIGIN,
  buildAuthenticatorData,
  buildClientDataJSON,
  buildFlags,
  coseKeyFromPublicKey,
  generateKey,
  randomBytes,
  signWithKey,
  type GeneratedKey,
} from "./fixtures.ts";
import { WebAuthnVerifier, type StoredCredential } from "../src/webauthn.ts";
import {
  COSE_ALG_EDDSA,
  COSE_ALG_ES256,
  COSE_ALG_RS256,
} from "../src/cose.ts";

const TTL_MS = 60_000;

interface AuthHarness {
  verifier: WebAuthnVerifier;
  store: InMemoryChallengeStore;
  now: number;
  challenge: Uint8Array;
  key: GeneratedKey;
  credentialId: Uint8Array;
  credential: StoredCredential;
}

function makeAuthHarness(overrides?: {
  alg?: number;
  backupEligible?: boolean;
  requireUserVerification?: boolean;
  signCount?: number;
}): AuthHarness {
  const alg = overrides?.alg ?? COSE_ALG_ES256;
  const key = generateKey(alg);
  const credentialId = randomBytes(32);
  const coseKey = coseKeyFromPublicKey(key.publicKey, alg);
  const store = new InMemoryChallengeStore();
  const now = 1_700_000_000_000;
  const challenge = randomBytes(32);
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
    requireUserVerification: overrides?.requireUserVerification,
  });
  const credential: StoredCredential = Object.freeze({
    credentialId,
    cosePublicKey: coseKey,
    publicKey: key.publicKey,
    alg,
    signCount: overrides?.signCount ?? 10,
    backupEligible: overrides?.backupEligible ?? false,
    backupState: false,
    userVerified: true,
    frozen: false,
  });
  return { verifier, store, now, challenge, key, credentialId, credential };
}

interface Assertion {
  authData: Uint8Array;
  clientDataJSON: Uint8Array;
  signature: Uint8Array;
}

function buildAssertion(
  harness: AuthHarness,
  options: {
    signCount?: number;
    flags?: number;
    be?: boolean;
    bs?: boolean;
    uv?: boolean;
    up?: boolean;
    at?: boolean;
    origin?: string;
    crossOrigin?: boolean;
    topOrigin?: string | null;
    clientType?: string;
    challenge?: Uint8Array;
  } = {},
): Assertion {
  const be = options.be ?? harness.credential.backupEligible;
  const bs = options.bs ?? false;
  const flags =
    options.flags ??
    buildFlags({
      at: options.at ?? false,
      uv: options.uv ?? true,
      up: options.up ?? true,
      be,
      bs,
    });
  const authData = buildAuthenticatorData(
    RP_ID,
    flags,
    options.signCount ?? 11,
    null,
  );
  const clientDataJSON = buildClientDataJSON({
    type: options.clientType ?? "webauthn.get",
    challenge: options.challenge ?? harness.challenge,
    origin: options.origin ?? ORIGIN,
    crossOrigin: options.crossOrigin,
    topOrigin: options.topOrigin,
  });
  const clientDataHash = createHash("sha256").update(clientDataJSON).digest();
  const signature = signWithKey(
    harness.key,
    concatBytesLocal(authData, clientDataHash),
  );
  return { authData, clientDataJSON, signature };
}

function concatBytesLocal(left: Uint8Array, right: Uint8Array): Uint8Array {
  const output = new Uint8Array(left.length + right.length);
  output.set(left, 0);
  output.set(right, left.length);
  return output;
}

function expectCode(error: unknown, code: ErrorCode["value"]): boolean {
  assert.ok(error instanceof WebAuthnEngineError, `got ${String(error)}`);
  assert.equal((error as WebAuthnEngineError).code, code);
  return true;
}

for (const alg of [COSE_ALG_ES256, COSE_ALG_EDDSA, COSE_ALG_RS256]) {
  test(`authentication verifies a real ${alg} assertion and updates signCount`, () => {
    const harness = makeAuthHarness({ alg, signCount: 10 });
    const assertion = buildAssertion(harness, { signCount: 42 });
    const result = harness.verifier.verifyAuthentication(
      {
        credentialId: harness.credentialId,
        clientDataJSON: assertion.clientDataJSON,
        authenticatorData: assertion.authData,
        signature: assertion.signature,
        storedCredential: harness.credential,
      },
      harness.now,
    );
    assert.equal(result.signCount, 42);
    assert.equal(result.credential.signCount, 42);
    assert.equal(result.credential.frozen, false);
    assert.equal(harness.store.size, 0);
  });
}

test("rejects a tampered signature", () => {
  const harness = makeAuthHarness();
  const assertion = buildAssertion(harness);
  const badSignature = Uint8Array.from(assertion.signature);
  badSignature[0] ^= 0x01;
  assert.throws(
    () =>
      harness.verifier.verifyAuthentication(
        {
          credentialId: harness.credentialId,
          clientDataJSON: assertion.clientDataJSON,
          authenticatorData: assertion.authData,
          signature: badSignature,
          storedCredential: harness.credential,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.SignatureInvalid),
  );
});

test("rejects assertion when UP is clear", () => {
  const harness = makeAuthHarness();
  const assertion = buildAssertion(harness, { up: false });
  assert.throws(
    () =>
      harness.verifier.verifyAuthentication(
        {
          credentialId: harness.credentialId,
          clientDataJSON: assertion.clientDataJSON,
          authenticatorData: assertion.authData,
          signature: assertion.signature,
          storedCredential: harness.credential,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.FlagsPolicyViolation),
  );
});

test("UV policy blocks a non-user-verified assertion by default", () => {
  const harness = makeAuthHarness();
  const assertion = buildAssertion(harness, { uv: false });
  assert.throws(
    () =>
      harness.verifier.verifyAuthentication(
        {
          credentialId: harness.credentialId,
          clientDataJSON: assertion.clientDataJSON,
          authenticatorData: assertion.authData,
          signature: assertion.signature,
          storedCredential: harness.credential,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.UserVerificationRequired),
  );
});

test("UV-less assertion passes when policy does not require verification", () => {
  const harness = makeAuthHarness({ requireUserVerification: false });
  const assertion = buildAssertion(harness, { uv: false });
  const result = harness.verifier.verifyAuthentication(
    {
      credentialId: harness.credentialId,
      clientDataJSON: assertion.clientDataJSON,
      authenticatorData: assertion.authData,
      signature: assertion.signature,
      storedCredential: harness.credential,
    },
    harness.now,
  );
  assert.equal(result.userVerified, false);
});

test("rejects AT flag / attested credential data on an assertion", () => {
  const harness = makeAuthHarness();
  const assertion = buildAssertion(harness, { at: true });
  assert.throws(
    () =>
      harness.verifier.verifyAuthentication(
        {
          credentialId: harness.credentialId,
          clientDataJSON: assertion.clientDataJSON,
          authenticatorData: assertion.authData,
          signature: assertion.signature,
          storedCredential: harness.credential,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.AuthenticatorDataError),
  );
});

test("rejects cross-origin phishing and forged topOrigin on login", () => {
  const harness = makeAuthHarness();
  const phishing = buildAssertion(harness, { origin: "https://evil.example" });
  assert.throws(
    () =>
      harness.verifier.verifyAuthentication(
        {
          credentialId: harness.credentialId,
          clientDataJSON: phishing.clientDataJSON,
          authenticatorData: phishing.authData,
          signature: phishing.signature,
          storedCredential: harness.credential,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.OriginRejected),
  );

  const harness2 = makeAuthHarness();
  const forged = buildAssertion(harness2, {
    crossOrigin: true,
    topOrigin: "https://attacker.top",
    origin: "https://embedded.partner.test",
  });
  assert.throws(
    () =>
      harness2.verifier.verifyAuthentication(
        {
          credentialId: harness2.credentialId,
          clientDataJSON: forged.clientDataJSON,
          authenticatorData: forged.authData,
          signature: forged.signature,
          storedCredential: harness2.credential,
        },
        harness2.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.TopOriginRejected),
  );
});

test("accepts allowlisted cross-origin login", () => {
  const harness = makeAuthHarness();
  const assertion = buildAssertion(harness, {
    crossOrigin: true,
    topOrigin: TOP_ORIGIN,
    origin: "https://embedded.partner.test",
  });
  assert.doesNotThrow(() =>
    harness.verifier.verifyAuthentication(
      {
        credentialId: harness.credentialId,
        clientDataJSON: assertion.clientDataJSON,
        authenticatorData: assertion.authData,
        signature: assertion.signature,
        storedCredential: harness.credential,
      },
      harness.now,
    ),
  );
});

test("rejects wrong clientData type and mismatched rpIdHash", () => {
  const harness = makeAuthHarness();
  const wrongType = buildAssertion(harness, { clientType: "webauthn.create" });
  assert.throws(
    () =>
      harness.verifier.verifyAuthentication(
        {
          credentialId: harness.credentialId,
          clientDataJSON: wrongType.clientDataJSON,
          authenticatorData: wrongType.authData,
          signature: wrongType.signature,
          storedCredential: harness.credential,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.TypeMismatch),
  );

  const harness2 = makeAuthHarness();
  const wrongRp = buildAuthenticatorData(
    "evil.example",
    buildFlags({ at: false }),
    11,
    null,
  );
  const clientDataJSON = buildClientDataJSON({
    type: "webauthn.get",
    challenge: harness2.challenge,
  });
  const signature = signWithKey(
    harness2.key,
    concatBytesLocal(
      wrongRp,
      createHash("sha256").update(clientDataJSON).digest(),
    ),
  );
  assert.throws(
    () =>
      harness2.verifier.verifyAuthentication(
        {
          credentialId: harness2.credentialId,
          clientDataJSON,
          authenticatorData: wrongRp,
          signature,
          storedCredential: harness2.credential,
        },
        harness2.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.RpIdHashMismatch),
  );
});

test("BE flag is immutable after registration", () => {
  const harness = makeAuthHarness({ backupEligible: false });
  const assertion = buildAssertion(harness, { be: true, bs: true });
  assert.throws(
    () =>
      harness.verifier.verifyAuthentication(
        {
          credentialId: harness.credentialId,
          clientDataJSON: assertion.clientDataJSON,
          authenticatorData: assertion.authData,
          signature: assertion.signature,
          storedCredential: harness.credential,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.FlagsPolicyViolation),
  );
});

test("BS=1 with BE=0 is rejected on assertions too", () => {
  const harness = makeAuthHarness({ backupEligible: false });
  const assertion = buildAssertion(harness, { be: false, bs: true });
  assert.throws(
    () =>
      harness.verifier.verifyAuthentication(
        {
          credentialId: harness.credentialId,
          clientDataJSON: assertion.clientDataJSON,
          authenticatorData: assertion.authData,
          signature: assertion.signature,
          storedCredential: harness.credential,
        },
        harness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.FlagsPolicyViolation),
  );
});

test("signCount regression on non-backup credential freezes the credential", () => {
  const harness = makeAuthHarness({ backupEligible: false, signCount: 50 });
  const assertion = buildAssertion(harness, { signCount: 50 });
  let caught: unknown;
  try {
    harness.verifier.verifyAuthentication(
      {
        credentialId: harness.credentialId,
        clientDataJSON: assertion.clientDataJSON,
        authenticatorData: assertion.authData,
        signature: assertion.signature,
        storedCredential: harness.credential,
      },
      harness.now,
    );
  } catch (error) {
    caught = error;
  }
  assert.ok(caught instanceof CloneDetectedError);
  assert.equal((caught as CloneDetectedError).code, ErrorCode.CloneDetected);
  const frozen = (caught as CloneDetectedError).frozenCredential;
  assert.ok(frozen);
  assert.equal(frozen?.frozen, true);

  // The frozen credential must now be refused outright.
  assert.throws(
    () =>
      harness.verifier.verifyAuthentication(
        {
          credentialId: harness.credentialId,
          clientDataJSON: assertion.clientDataJSON,
          authenticatorData: assertion.authData,
          signature: assertion.signature,
          storedCredential: frozen as StoredCredential,
        },
        harness.now,
      ),
    (error: unknown) => error instanceof CredentialFrozenError,
  );
});

test("signCount decrease is a clone, and zero-to-zero is tolerated", () => {
  const decreaseHarness = makeAuthHarness({
    backupEligible: false,
    signCount: 30,
  });
  const decrease = buildAssertion(decreaseHarness, { signCount: 29 });
  assert.throws(
    () =>
      decreaseHarness.verifier.verifyAuthentication(
        {
          credentialId: decreaseHarness.credentialId,
          clientDataJSON: decrease.clientDataJSON,
          authenticatorData: decrease.authData,
          signature: decrease.signature,
          storedCredential: decreaseHarness.credential,
        },
        decreaseHarness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.CloneDetected),
  );

  // Authenticators that never implement a counter stay at 0/0 without alerts.
  const zeroHarness = makeAuthHarness({ backupEligible: false, signCount: 0 });
  const zero = buildAssertion(zeroHarness, { signCount: 0 });
  const result = zeroHarness.verifier.verifyAuthentication(
    {
      credentialId: zeroHarness.credentialId,
      clientDataJSON: zero.clientDataJSON,
      authenticatorData: zero.authData,
      signature: zero.signature,
      storedCredential: zeroHarness.credential,
    },
    zeroHarness.now,
  );
  assert.equal(result.signCount, 0);

  // Once a positive counter has been seen, returning to zero is a clone.
  const resetHarness = makeAuthHarness({ backupEligible: false, signCount: 10 });
  const reset = buildAssertion(resetHarness, { signCount: 0 });
  assert.throws(
    () =>
      resetHarness.verifier.verifyAuthentication(
        {
          credentialId: resetHarness.credentialId,
          clientDataJSON: reset.clientDataJSON,
          authenticatorData: reset.authData,
          signature: reset.signature,
          storedCredential: resetHarness.credential,
        },
        resetHarness.now,
      ),
    (error: unknown) => expectCode(error, ErrorCode.CloneDetected),
  );
});

test("backup-eligible passkeys are exempt from signCount clone detection", () => {
  const harness = makeAuthHarness({ backupEligible: true, signCount: 99 });
  const assertion = buildAssertion(harness, {
    be: true,
    bs: true,
    signCount: 5,
  });
  const result = harness.verifier.verifyAuthentication(
    {
      credentialId: harness.credentialId,
      clientDataJSON: assertion.clientDataJSON,
      authenticatorData: assertion.authData,
      signature: assertion.signature,
      storedCredential: harness.credential,
    },
    harness.now,
  );
  assert.equal(result.signCount, 5);
  assert.equal(result.credential.frozen, false);
});

test("login challenge is single use", () => {
  const harness = makeAuthHarness();
  const assertion = buildAssertion(harness);
  const input = {
    credentialId: harness.credentialId,
    clientDataJSON: assertion.clientDataJSON,
    authenticatorData: assertion.authData,
    signature: assertion.signature,
    storedCredential: harness.credential,
  };
  harness.verifier.verifyAuthentication(input, harness.now);
  assert.throws(
    () => harness.verifier.verifyAuthentication(input, harness.now),
    (error: unknown) => expectCode(error, ErrorCode.ChallengeNotFound),
  );
});
