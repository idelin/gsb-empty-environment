import { QpackNeedMoreDataError } from "./errors.ts";
import {
  huffmanDecode,
  huffmanEncode,
  huffmanEncodedLength,
} from "./huffman.ts";

const textEncoder = new TextEncoder();
const textDecoder = new TextDecoder();

export const MAX_QPACK_INTEGER = (1n << 62n) - 1n;

export type BytesLike = string | Uint8Array | ArrayBuffer | ArrayBufferView;

export interface DecodedInteger {
  value: number;
  valueBigInt: bigint;
  firstByte: number;
  bytesRead: number;
  nextOffset: number;
}

export interface EncodedStringContent {
  bytes: Uint8Array;
  huffman: boolean;
}

export interface DecodedString {
  value: Uint8Array;
  huffman: boolean;
  bytesRead: number;
  nextOffset: number;
}

export interface StringEncodeOptions {
  huffman?: boolean | "auto";
  firstByte?: number;
  prefixBits?: number;
}

export function toUint8Array(value: BytesLike): Uint8Array {
  if (value instanceof Uint8Array) {
    return value;
  }
  if (typeof value === "string") {
    return textEncoder.encode(value);
  }
  if (value instanceof ArrayBuffer) {
    return new Uint8Array(value);
  }
  if (ArrayBuffer.isView(value)) {
    return new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
  }
  throw new TypeError("expected a string, Uint8Array, ArrayBuffer, or ArrayBufferView");
}

export function bytesToText(value: Uint8Array): string {
  return textDecoder.decode(value);
}

export function bytesEqual(a: Uint8Array, b: Uint8Array): boolean {
  if (a.length !== b.length) {
    return false;
  }
  for (let index = 0; index < a.length; index += 1) {
    if (a[index] !== b[index]) {
      return false;
    }
  }
  return true;
}

export function concatBytes(...chunks: readonly Uint8Array[]): Uint8Array {
  let length = 0;
  for (const chunk of chunks) {
    length += chunk.length;
  }
  const result = new Uint8Array(length);
  let offset = 0;
  for (const chunk of chunks) {
    result.set(chunk, offset);
    offset += chunk.length;
  }
  return result;
}

export class ByteWriter {
  private buffer: Uint8Array;
  private length = 0;

  constructor(initialCapacity = 64) {
    this.buffer = new Uint8Array(Math.max(1, initialCapacity));
  }

  get size(): number {
    return this.length;
  }

  private ensure(extra: number): void {
    const required = this.length + extra;
    if (required <= this.buffer.length) {
      return;
    }
    let nextLength = this.buffer.length;
    while (nextLength < required) {
      nextLength *= 2;
    }
    const next = new Uint8Array(nextLength);
    next.set(this.buffer.subarray(0, this.length));
    this.buffer = next;
  }

  writeByte(value: number): this {
    if (!Number.isInteger(value) || value < 0 || value > 0xff) {
      throw new RangeError("byte must be an integer in [0, 255]");
    }
    this.ensure(1);
    this.buffer[this.length] = value;
    this.length += 1;
    return this;
  }

  writeBytes(value: Uint8Array): this {
    this.ensure(value.length);
    this.buffer.set(value, this.length);
    this.length += value.length;
    return this;
  }

  writePrefixedInteger(
    value: number | bigint,
    prefixBits: number,
    firstByte = 0,
  ): this {
    this.writeBytes(encodePrefixedInteger(value, prefixBits, firstByte));
    return this;
  }

  writeString(value: BytesLike, options: StringEncodeOptions = {}): this {
    this.writeBytes(encodeString(value, options));
    return this;
  }

  toUint8Array(): Uint8Array {
    return this.buffer.slice(0, this.length);
  }
}

export class ByteReader {
  readonly bytes: Uint8Array;
  offset: number;
  readonly maxStringLength: number;

  constructor(
    bytes: Uint8Array,
    offset = 0,
    maxStringLength = 16 * 1024 * 1024,
  ) {
    this.bytes = bytes;
    this.offset = offset;
    this.maxStringLength = maxStringLength;
  }

  get remaining(): number {
    return this.bytes.length - this.offset;
  }

  get eof(): boolean {
    return this.offset >= this.bytes.length;
  }

  readByte(): number {
    if (this.offset >= this.bytes.length) {
      throw new QpackNeedMoreDataError();
    }
    const value = this.bytes[this.offset];
    this.offset += 1;
    return value;
  }

  peekByte(): number {
    if (this.offset >= this.bytes.length) {
      throw new QpackNeedMoreDataError();
    }
    return this.bytes[this.offset];
  }

  readBytes(length: number): Uint8Array {
    if (!Number.isInteger(length) || length < 0) {
      throw new RangeError("length must be a non-negative integer");
    }
    if (this.remaining < length) {
      throw new QpackNeedMoreDataError();
    }
    const value = this.bytes.subarray(this.offset, this.offset + length);
    this.offset += length;
    return value;
  }

  readPrefixedInteger(prefixBits: number): DecodedInteger {
    const firstByte = this.readByte();
    return this.readPrefixedIntegerFromFirstByte(firstByte, prefixBits);
  }

  readPrefixedIntegerFromFirstByte(
    firstByte: number,
    prefixBits: number,
  ): DecodedInteger {
    validatePrefixBits(prefixBits);
    const start = this.offset - 1;
    const prefixMask = (1 << prefixBits) - 1;
    let value = BigInt(firstByte & prefixMask);

    if ((firstByte & prefixMask) === prefixMask) {
      let shift = 0n;
      let continuationBytes = 0;
      for (;;) {
        const next = this.readByte();
        continuationBytes += 1;
        value += BigInt(next & 0x7f) << shift;
        if (value > MAX_QPACK_INTEGER) {
          throw new RangeError("QPACK integer exceeds 62 bits");
        }
        if ((next & 0x80) === 0) {
          break;
        }
        shift += 7n;
        if (continuationBytes > 9) {
          throw new RangeError("QPACK integer encoding is too long");
        }
      }
    }

    return {
      value: Number(value),
      valueBigInt: value,
      firstByte,
      bytesRead: this.offset - start,
      nextOffset: this.offset,
    };
  }

  readString(prefixBits = 7): DecodedString {
    const firstByte = this.readByte();
    return this.readStringFromFirstByte(firstByte, prefixBits);
  }

  readStringFromFirstByte(firstByte: number, prefixBits = 7): DecodedString {
    const start = this.offset - 1;
    const length = this.readPrefixedIntegerFromFirstByte(firstByte, prefixBits);
    const isHuffman = (firstByte & (1 << prefixBits)) !== 0;
    if (length.value > this.maxStringLength) {
      throw new RangeError("QPACK string exceeds configured maximum length");
    }
    const raw = this.readBytes(length.value);
    return {
      value: isHuffman ? huffmanDecode(raw) : raw,
      huffman: isHuffman,
      bytesRead: this.offset - start,
      nextOffset: this.offset,
    };
  }

  skipString(prefixBits = 7): DecodedString {
    const firstByte = this.readByte();
    return this.skipStringFromFirstByte(firstByte, prefixBits);
  }

  skipStringFromFirstByte(
    firstByte: number,
    prefixBits = 7,
  ): DecodedString {
    const start = this.offset - 1;
    const length = this.readPrefixedIntegerFromFirstByte(firstByte, prefixBits);
    if (length.value > this.maxStringLength) {
      throw new RangeError("QPACK string exceeds configured maximum length");
    }
    const value = this.readBytes(length.value);
    return {
      value,
      huffman: (firstByte & (1 << prefixBits)) !== 0,
      bytesRead: this.offset - start,
      nextOffset: this.offset,
    };
  }
}

function validatePrefixBits(prefixBits: number): void {
  if (!Number.isInteger(prefixBits) || prefixBits < 1 || prefixBits > 8) {
    throw new RangeError("prefixBits must be an integer in [1, 8]");
  }
}

function normalizeNonNegativeInteger(
  value: number | bigint,
  name: string,
): bigint {
  const result = typeof value === "bigint" ? value : BigInt(value);
  if (result < 0n) {
    throw new RangeError(`${name} must be non-negative`);
  }
  if (result > MAX_QPACK_INTEGER) {
    throw new RangeError(`${name} exceeds the QPACK 62-bit integer limit`);
  }
  if (typeof value === "number" && !Number.isSafeInteger(value)) {
    throw new RangeError(`${name} must be a safe integer or a bigint`);
  }
  return result;
}

export function encodePrefixedInteger(
  value: number | bigint,
  prefixBits: number,
  firstByte = 0,
): Uint8Array {
  validatePrefixBits(prefixBits);
  const output: number[] = [];
  const prefixMask = (1 << prefixBits) - 1;
  let remaining = normalizeNonNegativeInteger(value, "value");

  if (remaining < BigInt(prefixMask)) {
    output.push((firstByte | Number(remaining)) & 0xff);
    return Uint8Array.from(output);
  }

  output.push((firstByte | prefixMask) & 0xff);
  remaining -= BigInt(prefixMask);
  while (remaining >= 128n) {
    output.push(0x80 | Number(remaining & 0x7fn));
    remaining >>= 7n;
  }
  output.push(Number(remaining));
  return Uint8Array.from(output);
}

export const encodeInteger = encodePrefixedInteger;

export function decodePrefixedInteger(
  bytes: Uint8Array,
  prefixBits: number,
  offset = 0,
): DecodedInteger {
  return new ByteReader(bytes, offset).readPrefixedInteger(prefixBits);
}

export const decodeInteger = decodePrefixedInteger;

export function decodePrefixedIntegerValue(
  bytes: Uint8Array,
  prefixBits: number,
  offset = 0,
): number {
  return decodePrefixedInteger(bytes, prefixBits, offset).value;
}

export function decodePrefixedIntegerBigInt(
  bytes: Uint8Array,
  prefixBits: number,
  offset = 0,
): bigint {
  return decodePrefixedInteger(bytes, prefixBits, offset).valueBigInt;
}

export function encodeStringContent(
  value: BytesLike,
  huffman: boolean | "auto" = "auto",
): EncodedStringContent {
  const raw = toUint8Array(value);
  const encodedLength = huffmanEncodedLength(raw);
  const useHuffman =
    huffman === true || (huffman === "auto" && encodedLength < raw.length);
  return {
    bytes: useHuffman ? huffmanEncode(raw) : raw,
    huffman: useHuffman,
  };
}

export function encodeString(
  value: BytesLike,
  options: StringEncodeOptions = {},
): Uint8Array {
  const prefixBits = options.prefixBits ?? 7;
  validatePrefixBits(prefixBits);
  const content = encodeStringContent(value, options.huffman ?? "auto");
  const hbit = content.huffman ? 1 << prefixBits : 0;
  return concatBytes(
    encodePrefixedInteger(
      content.bytes.length,
      prefixBits,
      (options.firstByte ?? 0) | hbit,
    ),
    content.bytes,
  );
}

export function decodeString(
  bytes: Uint8Array,
  prefixBits = 7,
  offset = 0,
  maxStringLength = 16 * 1024 * 1024,
): DecodedString {
  return new ByteReader(bytes, offset, maxStringLength).readString(prefixBits);
}

export function decodeStringText(
  bytes: Uint8Array,
  prefixBits = 7,
  offset = 0,
  maxStringLength = 16 * 1024 * 1024,
): string {
  return bytesToText(decodeString(bytes, prefixBits, offset, maxStringLength).value);
}
