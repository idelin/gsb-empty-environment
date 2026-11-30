import { test } from "node:test";
import assert from "node:assert/strict";
import { parseClientDataJSON } from "../src/clientData.ts";
import { ClientDataError } from "../src/errors.ts";
import { ORIGIN, TOP_ORIGIN, buildClientDataJSON, randomBytes } from "./fixtures.ts";

test("parses a standard create clientDataJSON", () => {
  const challenge = randomBytes(16);
  const raw = buildClientDataJSON({ type: "webauthn.create", challenge });
  const parsed = parseClientDataJSON(raw);
  assert.equal(parsed.type, "webauthn.create");
  assert.deepEqual(parsed.challenge, challenge);
  assert.equal(parsed.origin, ORIGIN);
  assert.equal(parsed.crossOrigin, false);
  assert.equal(parsed.topOrigin, null);
});

test("parses cross-origin and topOrigin metadata", () => {
  const raw = buildClientDataJSON({
    type: "webauthn.get",
    challenge: randomBytes(8),
    crossOrigin: true,
    topOrigin: TOP_ORIGIN,
  });
  const parsed = parseClientDataJSON(raw);
  assert.equal(parsed.crossOrigin, true);
  assert.equal(parsed.topOrigin, TOP_ORIGIN);
});

test("rejects malformed JSON and non-object payloads", () => {
  assert.throws(
    () => parseClientDataJSON(new TextEncoder().encode("{not json")),
    ClientDataError,
  );
  assert.throws(
    () => parseClientDataJSON(new TextEncoder().encode("[1,2]")),
    ClientDataError,
  );
  assert.throws(
    () => parseClientDataJSON(new TextEncoder().encode("\"string\"")),
    ClientDataError,
  );
});

test("rejects missing or mistyped required fields", () => {
  const base = {
    type: "webauthn.get",
    challenge: "AAAA",
    origin: ORIGIN,
  };
  for (const field of ["type", "challenge", "origin"]) {
    const record = { ...base };
    delete (record as Record<string, unknown>)[field];
    assert.throws(
      () => parseClientDataJSON(new TextEncoder().encode(JSON.stringify(record))),
      ClientDataError,
    );
  }
  assert.throws(
    () =>
      parseClientDataJSON(
        new TextEncoder().encode(
          JSON.stringify({ ...base, crossOrigin: "yes" }),
        ),
      ),
    ClientDataError,
  );
});

test("rejects challenge values that are not base64url", () => {
  const raw = new TextEncoder().encode(
    JSON.stringify({
      type: "webauthn.get",
      challenge: "not valid!",
      origin: ORIGIN,
    }),
  );
  assert.throws(() => parseClientDataJSON(raw), ClientDataError);
});
