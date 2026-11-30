import { test } from "node:test";
import assert from "node:assert/strict";
import { InMemoryChallengeStore } from "../src/challengeStore.ts";
import { ErrorCode, WebAuthnEngineError } from "../src/errors.ts";
import { base64urlDecode, base64urlEncode } from "../src/encoding.ts";
import { randomBytes } from "./fixtures.ts";

test("issues and consumes a challenge exactly once", () => {
  const store = new InMemoryChallengeStore();
  const challenge = randomBytes(32);
  const now = 1000;
  store.issue(challenge, 100, now);
  assert.equal(store.size, 1);
  store.consume(challenge, now + 50);
  assert.equal(store.size, 0);
  assert.throws(
    () => store.consume(challenge, now + 50),
    (error: unknown) =>
      error instanceof WebAuthnEngineError &&
      (error as WebAuthnEngineError).code === ErrorCode.ChallengeNotFound,
  );
});

test("rejects expired challenges while still consuming them", () => {
  const store = new InMemoryChallengeStore();
  const challenge = randomBytes(16);
  const now = 0;
  store.issue(challenge, 100, now);
  assert.throws(
    () => store.consume(challenge, now + 100),
    (error: unknown) =>
      (error as WebAuthnEngineError).code === ErrorCode.ChallengeExpired,
  );
  assert.equal(store.size, 0);
});

test("keeps distinct challenges independent", () => {
  const store = new InMemoryChallengeStore();
  const first = randomBytes(16);
  const second = randomBytes(16);
  store.issue(first, 100, 0);
  store.issue(second, 100, 0);
  assert.equal(store.size, 2);
  store.consume(first, 10);
  assert.doesNotThrow(() => store.consume(second, 10));
  assert.equal(store.size, 0);
});

test("rejects invalid issue arguments", () => {
  const store = new InMemoryChallengeStore();
  assert.throws(() => store.issue(new Uint8Array(0), 100));
  assert.throws(() => store.issue(randomBytes(4), 0));
  assert.throws(() => store.issue(randomBytes(4), -1));
});

test("base64url round trips arbitrary byte lengths", () => {
  for (let length = 0; length <= 8; length += 1) {
    const bytes = randomBytes(length);
    const encoded = base64urlEncode(bytes);
    assert.ok(!encoded.includes("="));
    assert.deepEqual(base64urlDecode(encoded), bytes);
  }
});

test("base64url decode rejects padding and illegal characters", () => {
  assert.throws(() => base64urlDecode("AAAA="));
  assert.throws(() => base64urlDecode("AA!A"));
  assert.throws(() => base64urlDecode("A"));
});
