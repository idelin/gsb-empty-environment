import { test } from "node:test";
import assert from "node:assert/strict";
import {
  CborMap,
  cborEqual,
  concatBytes,
  decodeCbor,
  decodeCborItem,
  encodeCbor,
} from "../src/cbor.ts";
import { CborDecodeError } from "../src/errors.ts";

function expectReject(bytes: number[] | Uint8Array): void {
  const input = Array.isArray(bytes) ? Uint8Array.from(bytes) : bytes;
  assert.throws(
    () => decodeCbor(input),
    (error: unknown) => error instanceof CborDecodeError,
  );
}

test("decodes the full deterministic value set", () => {
  assert.equal(decodeCbor(Uint8Array.of(0x00)), 0);
  assert.equal(decodeCbor(Uint8Array.of(0x17)), 23);
  assert.equal(decodeCbor(Uint8Array.of(0x18, 0x18)), 24);
  assert.equal(decodeCbor(Uint8Array.of(0x19, 0x01, 0x00)), 256);
  // 2^24 fills the full uint32 width, so it is a minimal width-4 encoding.
  assert.equal(decodeCbor(Uint8Array.of(0x1a, 0x01, 0x00, 0x00, 0x00)), 16777216);
  // 2^56 fills the full uint64 width.
  assert.equal(
    decodeCbor(Uint8Array.of(0x1b, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00)),
    72057594037927936n,
  );
  assert.equal(decodeCbor(Uint8Array.of(0x20)), -1);
  assert.equal(decodeCbor(Uint8Array.of(0x39, 0x01, 0x00)), -257);
  assert.equal(decodeCbor(Uint8Array.of(0xf4)), false);
  assert.equal(decodeCbor(Uint8Array.of(0xf5)), true);
  assert.equal(decodeCbor(Uint8Array.of(0xf6)), null);
  assert.equal(decodeCbor(Uint8Array.of(0xf7)), undefined);
  assert.deepEqual(decodeCbor(Uint8Array.of(0x42, 0xde, 0xad)), Uint8Array.from([0xde, 0xad]));
  assert.equal(decodeCbor(Uint8Array.of(0x61, 0x78)), "x");
  assert.deepEqual(decodeCbor(Uint8Array.of(0x82, 0x01, 0x02)), [1, 2]);
  const map = decodeCbor(Uint8Array.of(0xa1, 0x01, 0x02));
  assert.ok(map instanceof CborMap);
  assert.equal(map.get(1), 2);
});

test("rejects non-minimal integer encodings", () => {
  expectReject([0x18, 0x05]); // 5 encoded in one byte
  expectReject([0x18, 0x17]); // 23 encoded in one byte
  expectReject([0x38, 0x17]); // negative -24 non-minimal
  // Leading zero bytes inside a chosen fixed width remain canonical.
  assert.equal(decodeCbor(Uint8Array.of(0x19, 0x00, 0x18)), 24);
  assert.equal(decodeCbor(Uint8Array.of(0x1a, 0x00, 0x00, 0x01, 0x00)), 256);
  assert.equal(decodeCbor(Uint8Array.of(0x1b, 0, 0, 0, 0, 0, 0, 1, 0)), 256);
});

test("rejects indefinite-length arrays, maps and strings", () => {
  expectReject([0x9f, 0x01, 0xff]); // indefinite array
  expectReject([0xbf, 0x01, 0x02, 0xff]); // indefinite map
  expectReject([0x7f, 0xff]); // indefinite text
  expectReject([0x5f, 0xff]); // indefinite bytes
  expectReject([0xff]); // stray break
});

test("rejects duplicate map keys (integer, text and byte string)", () => {
  expectReject([0xa2, 0x01, 0x01, 0x01, 0x02]); // duplicate int key 1
  expectReject([0xa2, 0x61, 0x78, 0x01, 0x61, 0x78, 0x02]); // duplicate "x"
  expectReject([
    0xa2, 0x42, 1, 2, 0x01, 0x42, 1, 2, 0x02,
  ]); // duplicate bstr key
});

test("rejects trailing bytes after the top-level item", () => {
  expectReject([0x01, 0x02]);
  expectReject([0x82, 0x01, 0x02, 0x03]);
  expectReject([0xa1, 0x01, 0x02, 0x00]);
});

test("rejects CBOR tags and reserved simple values", () => {
  expectReject([0xc0, 0x01]); // tag 0
  expectReject([0xd8, 0x64, 0x01]); // tag 100
  expectReject([0xf8, 0x00]); // simple(0)
  expectReject([0xf8, 0x14]); // simple(20) instead of false
  expectReject([0xf8, 0xff]); // simple(255)
  expectReject([0xe0]); // reserved simple 0
});

test("rejects truncated and malformed containers", () => {
  expectReject([0x82, 0x01]); // array declares 2, has 1
  expectReject([0xa1, 0x01]); // map missing value
  expectReject([0x42, 0x01]); // bytes declare 2, have 1
  expectReject([0x62, 0x78]); // text declares 2, have 1
  expectReject([]); // empty input
  expectReject([0x1a, 0x01, 0x02]); // truncated uint32
});

test("rejects invalid UTF-8 text strings", () => {
  expectReject([0x62, 0xff, 0xfe]);
});

test("enforces canonical floating-point encoding", () => {
  // 1.5 encoded as f32 instead of f16.
  expectReject([0xfa, 0x3f, 0xc0, 0x00, 0x00]);
  // f32 value encoded as f64.
  expectReject([
    0xfb, 0x3f, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  ]);
  // Non-canonical NaN payload in f16.
  expectReject([0xf9, 0x7e, 0x01]);
  // Canonical f16 NaN and normal half float are accepted.
  assert.ok(Number.isNaN(decodeCbor(Uint8Array.of(0xf9, 0x7e, 0x00)) as number));
  assert.equal(decodeCbor(Uint8Array.of(0xf9, 0x3e, 0x00)), 1.5);
});

test("round-trips nested deterministic structures through the encoder", () => {
  const value = new Map<string, unknown>([
    ["ints", [-1, 0, 24, 256, 65536]],
    ["bytes", new Uint8Array([1, 2, 3, 255])],
    ["nested", new Map<number, unknown>([[1, true], [2, null], [3, "ok"]])],
    ["floats", [1.5, Math.PI, Infinity, -Infinity, NaN]],
  ]);
  const encoded = encodeCbor(value);
  const decoded = decodeCbor(encoded);
  assert.ok(decoded instanceof CborMap);
  assert.deepEqual(decoded.get("ints"), [-1, 0, 24, 256, 65536]);
  assert.deepEqual(decoded.get("bytes"), new Uint8Array([1, 2, 3, 255]));
  const nested = decoded.get("nested");
  assert.ok(nested instanceof CborMap);
  assert.equal(nested.get(1), true);
  assert.equal(nested.get(2), null);
  assert.equal(nested.get(3), "ok");
});

test("encoder output is itself accepted by the strict decoder", () => {
  for (const value of [0, -1, 23, 24, 255, 256, 65535, 65536, 4294967296]) {
    assert.doesNotThrow(() => decodeCbor(encodeCbor(value)));
  }
});

test("decodeCborItem reports consumed length without requiring full input", () => {
  const item = encodeCbor(new Map<number, number>([[1, 2]]));
  const padded = concatBytes([item, Uint8Array.of(0x00, 0x00)]);
  const result = decodeCborItem(padded, 0);
  assert.equal(result.length, item.length);
  assert.ok(result.value instanceof CborMap);
});

test("cborEqual handles structural and byte string equality", () => {
  assert.ok(cborEqual(new Uint8Array([1, 2]), new Uint8Array([1, 2])));
  assert.ok(!cborEqual(new Uint8Array([1, 2]), new Uint8Array([1, 3])));
  assert.ok(cborEqual([1, [2, 3]], [1, [2, 3]]));
  assert.ok(!cborEqual([1, 2], [1, 3]));
});
