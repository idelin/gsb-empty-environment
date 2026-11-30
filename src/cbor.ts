import { timingSafeEqual } from "node:crypto";
import { CborDecodeError } from "./errors.ts";

/**
 * Values produced by the strict CBOR decoder.
 *
 * Only the subset of RFC 8949 used by WebAuthn/COSE is accepted:
 * unsigned/negative integers, byte strings, text strings, arrays, maps,
 * booleans, null, undefined and IEEE-754 floating point numbers.
 */
export type CborValue =
  | number
  | bigint
  | Uint8Array
  | string
  | boolean
  | null
  | undefined
  | CborValue[]
  | CborMap;

export class CborMap {
  readonly #pairs: ReadonlyArray<readonly [CborValue, CborValue]>;

  constructor(pairs: ReadonlyArray<readonly [CborValue, CborValue]>) {
    this.#pairs = pairs;
  }

  get size(): number {
    return this.#pairs.length;
  }

  entries(): IterableIterator<readonly [CborValue, CborValue]> {
    return this.#pairs[Symbol.iterator]();
  }

  keys(): CborValue[] {
    return this.#pairs.map((pair) => pair[0]);
  }

  values(): CborValue[] {
    return this.#pairs.map((pair) => pair[1]);
  }

  get(key: CborValue): CborValue | undefined {
    for (const [candidate, value] of this.#pairs) {
      if (cborEqual(candidate, key)) {
        return value;
      }
    }
    return undefined;
  }

  has(key: CborValue): boolean {
    return this.get(key) !== undefined;
  }
}

export function isCborMap(value: CborValue): value is CborMap {
  return value instanceof CborMap;
}

/** Structural equality used for duplicate-map-key detection. */
export function cborEqual(left: CborValue, right: CborValue): boolean {
  if (left === right) {
    return true;
  }
  if (left instanceof Uint8Array && right instanceof Uint8Array) {
    if (left.length !== right.length) {
      return false;
    }
    return timingSafeEqual(left, right);
  }
  if (Array.isArray(left) && Array.isArray(right)) {
    if (left.length !== right.length) {
      return false;
    }
    return left.every((item, index) => cborEqual(item, right[index]));
  }
  if (isCborMap(left) && isCborMap(right)) {
    if (left.size !== right.size) {
      return false;
    }
    for (const [key, value] of left.entries()) {
      const other = right.get(key);
      if (other === undefined || !cborEqual(value, other)) {
        return false;
      }
    }
    return true;
  }
  return false;
}

const MAJOR_UINT = 0;
const MAJOR_NINT = 1;
const MAJOR_BYTES = 2;
const MAJOR_TEXT = 3;
const MAJOR_ARRAY = 4;
const MAJOR_MAP = 5;
const MAJOR_TAG = 6;
const MAJOR_SIMPLE = 7;

const ADDITIONAL_INDEFINITE = 31;

const SIMPLE_FALSE = 20;
const SIMPLE_TRUE = 21;
const SIMPLE_NULL = 22;
const SIMPLE_UNDEFINED = 23;

const MAX_U64 = (1n << 64n) - 1n;

class CborReader {
  readonly #data: Uint8Array;
  #offset = 0;

  constructor(data: Uint8Array) {
    this.#data = data;
  }

  get remaining(): number {
    return this.#data.length - this.#offset;
  }

  readByte(): number {
    if (this.#offset >= this.#data.length) {
      throw new CborDecodeError("unexpected end of CBOR data");
    }
    return this.#data[this.#offset++];
  }

  readBytes(length: number): Uint8Array {
    if (length < 0 || length > this.remaining) {
      throw new CborDecodeError("CBOR byte string/container exceeds input length");
    }
    const slice = this.#data.subarray(this.#offset, this.#offset + length);
    this.#offset += length;
    return slice;
  }

  #readArgument(additional: number): bigint {
    if (additional < 24) {
      return BigInt(additional);
    }
    let width: number;
    switch (additional) {
      case 24:
        width = 1;
        break;
      case 25:
        width = 2;
        break;
      case 26:
        width = 4;
        break;
      case 27:
        width = 8;
        break;
      default:
        throw new CborDecodeError(`reserved CBOR additional information ${additional}`);
    }
    const bytes = this.readBytes(width);
    let value = 0n;
    for (const byte of bytes) {
      value = (value << 8n) | BigInt(byte);
    }
    // Core Deterministic Encoding (RFC 8949 §4.2.1): a value that fits in
    // the inline argument (0..23) must not use the one-byte width. The wider
    // fixed widths (2, 4, 8 bytes) are the shortest fixed width that can hold
    // the value, so leading zero bytes within them are permitted.
    if (width === 1 && value < 24n) {
      throw new CborDecodeError("non-minimal integer encoding");
    }
    return value;
  }

  #readHead(): { major: number; additional: number; argument: bigint } {
    const initial = this.readByte();
    const major = initial >> 5;
    const additional = initial & 0x1f;
    if (additional === ADDITIONAL_INDEFINITE) {
      throw new CborDecodeError("indefinite-length CBOR containers are not allowed");
    }
    return { major, additional, argument: this.#readArgument(additional) };
  }

  decode(): CborValue {
    const value = this.#decodeValue();
    if (this.remaining !== 0) {
      throw new CborDecodeError("trailing bytes after CBOR item");
    }
    return value;
  }

  decodeValue(): CborValue {
    return this.#decodeValue();
  }

  #decodeValue(): CborValue {
    const { major, additional, argument } = this.#readHead();
    switch (major) {
      case MAJOR_UINT:
        return bigintToNumber(argument);
      case MAJOR_NINT:
        if (argument > MAX_U64) {
          throw new CborDecodeError("negative integer outside RFC 8949 range");
        }
        return bigintToNumber(-1n - argument);
      case MAJOR_BYTES:
        return this.readBytes(Number(argument));
      case MAJOR_TEXT: {
        const bytes = this.readBytes(Number(argument));
        try {
          return new TextDecoder("utf-8", { fatal: true }).decode(bytes);
        } catch (cause) {
          throw new CborDecodeError("invalid UTF-8 text string", { cause });
        }
      }
      case MAJOR_ARRAY: {
        const length = Number(argument);
        const items: CborValue[] = new Array(length);
        for (let index = 0; index < length; index += 1) {
          items[index] = this.#decodeValue();
        }
        return items;
      }
      case MAJOR_MAP: {
        const length = Number(argument);
        const pairs: Array<[CborValue, CborValue]> = [];
        for (let index = 0; index < length; index += 1) {
          const key = this.#decodeValue();
          const value = this.#decodeValue();
          for (const [existingKey] of pairs) {
            if (cborEqual(existingKey, key)) {
              throw new CborDecodeError("duplicate CBOR map key");
            }
          }
          pairs.push([key, value]);
        }
        return new CborMap(pairs);
      }
      case MAJOR_TAG:
        throw new CborDecodeError(`CBOR tags are not allowed (tag ${argument})`);
      case MAJOR_SIMPLE:
        return this.#decodeSimple(additional, argument);
      default:
        throw new CborDecodeError(`unsupported CBOR major type ${major}`);
    }
  }

  #decodeSimple(additional: number, argument: bigint): CborValue {
    switch (additional) {
      case SIMPLE_FALSE:
        return false;
      case SIMPLE_TRUE:
        return true;
      case SIMPLE_NULL:
        return null;
      case SIMPLE_UNDEFINED:
        return undefined;
      case 24:
        throw new CborDecodeError(`unassigned simple value ${argument}`);
      case 25: {
        const value = decodeHalfFloat(Number(argument));
        if (Number.isNaN(value) && Number(argument) !== 0x7e00) {
          throw new CborDecodeError("non-canonical NaN encoding");
        }
        return value;
      }
      case 26: {
        const value = readFloat32(argument);
        if (floatEncodesAsHalf(value)) {
          throw new CborDecodeError("non-canonical float: f32 should be encoded as f16");
        }
        return value;
      }
      case 27: {
        const value = readFloat64(argument);
        if (floatEncodesAsFloat32(value)) {
          throw new CborDecodeError("non-canonical float: f64 should be encoded as f32/f16");
        }
        return value;
      }
      default:
        throw new CborDecodeError(`unsupported CBOR simple value ${additional}`);
    }
  }
}

function bigintToNumber(value: bigint): number | bigint {
  return value <= BigInt(Number.MAX_SAFE_INTEGER) ? Number(value) : value;
}

function decodeHalfFloat(bits: number): number {
  const sign = bits & 0x8000 ? -1 : 1;
  const exponent = (bits & 0x7c00) >> 10;
  const fraction = bits & 0x03ff;
  if (exponent === 0) {
    return sign * 5.9604644775390625e-8 * fraction;
  }
  if (exponent === 0x1f) {
    return fraction === 0 ? sign * Infinity : NaN;
  }
  return sign * Math.pow(2, exponent - 25) * (1024 + fraction);
}

function readFloat32(bits: bigint): number {
  const buffer = new ArrayBuffer(4);
  const view = new DataView(buffer);
  view.setUint32(0, Number(bits));
  return view.getFloat32(0);
}

function readFloat64(bits: bigint): number {
  const buffer = new ArrayBuffer(8);
  const view = new DataView(buffer);
  view.setBigUint64(0, bits);
  return view.getFloat64(0);
}

function floatEncodesAsHalf(value: number): boolean {
  if (Number.isNaN(value)) {
    return true;
  }
  return decodeHalfFloat(encodeHalfFloat(value)) === value;
}

function floatEncodesAsFloat32(value: number): boolean {
  return Math.fround(value) === value;
}

function encodeHalfFloat(value: number): number {
  const buffer = new ArrayBuffer(4);
  const view = new DataView(buffer);
  view.setFloat32(0, value);
  const bits = view.getUint32(0);
  const sign = (bits >>> 16) & 0x8000;
  const exponent = ((bits >>> 23) & 0xff) - 127 + 15;
  const mantissa = bits & 0x7fffff;
  if (exponent <= 0) {
    if (exponent < -10) {
      return sign;
    }
    return sign | ((mantissa | 0x800000) >>> (1 - exponent));
  }
  if (exponent >= 0x1f) {
    return sign | 0x7c00 | (mantissa ? 0x200 : 0);
  }
  if ((mantissa & 0x1fff) === 0) {
    return sign | (exponent << 10) | (mantissa >>> 13);
  }
  return 0x7e00;
}

/** Decode a single CBOR item, rejecting any trailing bytes. */
export function decodeCbor(input: Uint8Array): CborValue {
  return new CborReader(input).decode();
}

/** Decode one CBOR item and also report how many input bytes it consumed. */
export function decodeCborItem(input: Uint8Array, offset = 0): {
  value: CborValue;
  length: number;
} {
  const reader = new CborReader(input.subarray(offset));
  const value = reader.decodeValue();
  return { value, length: input.length - offset - reader.remaining };
}

/**
 * Deterministic CBOR encoder (RFC 8949 Core Deterministic Encoding).
 * Provided so callers/tests can build attestation objects without any
 * external CBOR dependency; the verification path itself only decodes.
 */
export type CborEncodable =
  | number
  | bigint
  | Uint8Array
  | string
  | boolean
  | null
  | undefined
  | CborEncodable[]
  | Map<CborEncodable, CborEncodable>
  | CborMap
  | { [key: string]: CborEncodable };

export function encodeCbor(value: CborEncodable): Uint8Array {
  const chunks: Uint8Array[] = [];
  encodeValue(value, chunks);
  return concatBytes(chunks);
}

function encodeValue(value: CborEncodable, chunks: Uint8Array[]): void {
  if (value instanceof Uint8Array) {
    encodeHead(MAJOR_BYTES, BigInt(value.length), chunks);
    chunks.push(value);
    return;
  }
  if (value instanceof CborMap) {
    encodeMap(
      value.keys().map((key) => [key, value.get(key) as CborEncodable]),
      chunks,
    );
    return;
  }
  if (value instanceof Map) {
    encodeMap(Array.from(value.entries()), chunks);
    return;
  }
  if (Array.isArray(value)) {
    encodeHead(MAJOR_ARRAY, BigInt(value.length), chunks);
    for (const item of value) {
      encodeValue(item, chunks);
    }
    return;
  }
  if (value === null) {
    chunks.push(Uint8Array.of((MAJOR_SIMPLE << 5) | SIMPLE_NULL));
    return;
  }
  if (value === undefined) {
    chunks.push(Uint8Array.of((MAJOR_SIMPLE << 5) | SIMPLE_UNDEFINED));
    return;
  }
  if (typeof value === "boolean") {
    chunks.push(
      Uint8Array.of((MAJOR_SIMPLE << 5) | (value ? SIMPLE_TRUE : SIMPLE_FALSE)),
    );
    return;
  }
  if (typeof value === "bigint") {
    encodeInteger(value, chunks);
    return;
  }
  if (typeof value === "number") {
    encodeNumber(value, chunks);
    return;
  }
  if (typeof value === "string") {
    const bytes = new TextEncoder().encode(value);
    encodeHead(MAJOR_TEXT, BigInt(bytes.length), chunks);
    chunks.push(bytes);
    return;
  }
  encodeMap(
    Object.entries(value).map(([key, item]) => [key, item] as [CborEncodable, CborEncodable]),
    chunks,
  );
}

function encodeInteger(value: bigint, chunks: Uint8Array[]): void {
  if (value >= 0n) {
    encodeHead(MAJOR_UINT, value, chunks);
  } else {
    encodeHead(MAJOR_NINT, -1n - value, chunks);
  }
}

function encodeNumber(value: number, chunks: Uint8Array[]): void {
  if (Number.isSafeInteger(value)) {
    encodeInteger(BigInt(value), chunks);
    return;
  }
  const half = encodeHalfFloat(value);
  if (decodeHalfFloat(half) === value) {
    chunks.push(
      Uint8Array.of(
        (MAJOR_SIMPLE << 5) | 25,
        (half >> 8) & 0xff,
        half & 0xff,
      ),
    );
    return;
  }
  const f32Buffer = new ArrayBuffer(4);
  const f32View = new DataView(f32Buffer);
  f32View.setFloat32(0, value);
  if (f32View.getFloat32(0) === value) {
    chunks.push(
      Uint8Array.of(
        (MAJOR_SIMPLE << 5) | 26,
        ...new Uint8Array(f32Buffer),
      ),
    );
    return;
  }
  const f64Buffer = new ArrayBuffer(8);
  new DataView(f64Buffer).setFloat64(0, value);
  chunks.push(
    Uint8Array.of((MAJOR_SIMPLE << 5) | 27, ...new Uint8Array(f64Buffer)),
  );
}

function encodeMap(
  pairs: ReadonlyArray<readonly [CborEncodable, CborEncodable]>,
  chunks: Uint8Array[],
): void {
  const encoded = pairs.map(([key, item]) => {
    const keyChunks: Uint8Array[] = [];
    encodeValue(key, keyChunks);
    const valueChunks: Uint8Array[] = [];
    encodeValue(item, valueChunks);
    return {
      key: concatBytes(keyChunks),
      value: concatBytes(valueChunks),
    };
  });
  encoded.sort((left, right) => compareEncodedKeys(left.key, right.key));
  encodeHead(MAJOR_MAP, BigInt(encoded.length), chunks);
  for (const pair of encoded) {
    chunks.push(pair.key, pair.value);
  }
}

/** RFC 8949 key ordering: bytewise, with the shorter sequence first on prefix. */
function compareEncodedKeys(left: Uint8Array, right: Uint8Array): number {
  const shared = Math.min(left.length, right.length);
  for (let index = 0; index < shared; index += 1) {
    if (left[index] !== right[index]) {
      return left[index] - right[index];
    }
  }
  return left.length - right.length;
}

function encodeHead(major: number, argument: bigint, chunks: Uint8Array[]): void {
  const prefix = major << 5;
  if (argument < 24n) {
    chunks.push(Uint8Array.of(prefix | Number(argument)));
    return;
  }
  const bytes = bigintToBytes(argument);
  const markerByWidth: Record<number, number> = {
    1: 24,
    2: 25,
    4: 26,
    8: 27,
  };
  const width =
    bytes.length <= 1 ? 1 : bytes.length <= 2 ? 2 : bytes.length <= 4 ? 4 : 8;
  const marker = markerByWidth[width];
  if (marker === undefined) {
    throw new CborDecodeError("CBOR argument does not fit in 64 bits");
  }
  const fixed = new Uint8Array(width);
  fixed.set(bytes, width - bytes.length);
  chunks.push(Uint8Array.of(prefix | marker), fixed);
}

function bigintToBytes(value: bigint): Uint8Array {
  if (value === 0n) {
    return Uint8Array.of(0);
  }
  const bytes: number[] = [];
  let current = value;
  while (current > 0n) {
    bytes.unshift(Number(current & 0xffn));
    current >>= 8n;
  }
  return Uint8Array.from(bytes);
}

export function concatBytes(parts: ReadonlyArray<Uint8Array>): Uint8Array {
  const total = parts.reduce((sum, part) => sum + part.length, 0);
  const output = new Uint8Array(total);
  let offset = 0;
  for (const part of parts) {
    output.set(part, offset);
    offset += part.length;
  }
  return output;
}
