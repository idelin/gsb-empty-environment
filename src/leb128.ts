import { fail } from "./errors.ts";

export interface LebDecodeResult<T> {
  readonly value: T;
  readonly bytesRead: number;
}

function canonicalMismatch(offset: number): never {
  return fail("LEB_NON_CANONICAL", "LEB128 value is not minimally encoded", offset);
}

function truncated(offset: number): never {
  return fail("LEB_TRUNCATED", "truncated LEB128 value", offset);
}

function tooLong(offset: number): never {
  return fail("LEB_TOO_LONG", "LEB128 value exceeds its declared bit width", offset);
}

function overflow(offset: number): never {
  return fail("LEB_OVERFLOW", "LEB128 value overflows its declared bit width", offset);
}

function encodedUnsigned(value: bigint): number[] {
  if (value < 0n) {
    throw new RangeError("unsigned LEB128 value cannot be negative");
  }
  const out: number[] = [];
  let current = value;
  do {
    let byte = Number(current & 0x7fn);
    current >>= 7n;
    if (current !== 0n) {
      byte |= 0x80;
    }
    out.push(byte);
  } while (current !== 0n);
  return out;
}

function encodedSigned(value: bigint): number[] {
  const out: number[] = [];
  let current = value;
  let more = true;
  while (more) {
    let byte = Number(current & 0x7fn);
    current >>= 7n;
    const signBitSet = (byte & 0x40) !== 0;
    more = !((current === 0n && !signBitSet) || (current === -1n && signBitSet));
    if (more) {
      byte |= 0x80;
    }
    out.push(byte);
  }
  return out;
}

function compareEncoding(
  bytes: Uint8Array,
  start: number,
  end: number,
  expected: readonly number[],
): void {
  if (end - start !== expected.length) {
    canonicalMismatch(start);
  }
  for (let i = 0; i < expected.length; i += 1) {
    if (bytes[start + i] !== expected[i]) {
      canonicalMismatch(start);
    }
  }
}

export function decodeUnsignedLeb12832(
  bytes: Uint8Array,
  offset = 0,
  end = bytes.length,
): LebDecodeResult<number> {
  const start = offset;
  let value = 0;

  for (let i = 0; i < 5; i += 1) {
    if (offset >= end) {
      if (i === 0) {
        truncated(start);
      }
      truncated(start);
    }
    const byte = bytes[offset]!;
    offset += 1;

    if (i === 4 && (byte & 0xf0) !== 0) {
      overflow(start);
    }

    value = (value | ((byte & 0x7f) << (7 * i))) >>> 0;
    if ((byte & 0x80) === 0) {
      compareEncoding(bytes, start, offset, encodedUnsigned(BigInt(value)));
      return { value, bytesRead: offset - start };
    }
  }

  return tooLong(start);
}

export function decodeSignedLeb12832(
  bytes: Uint8Array,
  offset = 0,
  end = bytes.length,
): LebDecodeResult<number> {
  const start = offset;
  let raw = 0n;

  for (let i = 0; i < 5; i += 1) {
    if (offset >= end) {
      truncated(start);
    }
    const byte = bytes[offset]!;
    offset += 1;

    if (i === 4) {
      if ((byte & 0x80) !== 0) {
        tooLong(start);
      }
      const payload = byte & 0x7f;
      const signExtension = payload & 0x70;
      if ((payload & 0x08) === 0 ? signExtension !== 0 : signExtension !== 0x70) {
        overflow(start);
      }
    }

    raw |= BigInt(byte & 0x7f) << BigInt(7 * i);
    if ((byte & 0x80) === 0) {
      const bits = 7 * (i + 1);
      if ((byte & 0x40) !== 0) {
        raw -= 1n << BigInt(bits);
      }
      if (raw < -2147483648n || raw > 2147483647n) {
        overflow(start);
      }
      const value = Number(raw);
      compareEncoding(bytes, start, offset, encodedSigned(raw));
      return { value, bytesRead: offset - start };
    }
  }

  return tooLong(start);
}

export function decodeUnsignedLeb12864(
  bytes: Uint8Array,
  offset = 0,
  end = bytes.length,
): LebDecodeResult<bigint> {
  const start = offset;
  let value = 0n;

  for (let i = 0; i < 10; i += 1) {
    if (offset >= end) {
      truncated(start);
    }
    const byte = bytes[offset]!;
    offset += 1;

    if (i === 9 && (byte & 0xfe) !== 0) {
      overflow(start);
    }

    value |= BigInt(byte & 0x7f) << BigInt(7 * i);
    if ((byte & 0x80) === 0) {
      compareEncoding(bytes, start, offset, encodedUnsigned(value));
      return { value, bytesRead: offset - start };
    }
  }

  return tooLong(start);
}

export function decodeSignedLeb12864(
  bytes: Uint8Array,
  offset = 0,
  end = bytes.length,
): LebDecodeResult<bigint> {
  const start = offset;
  let raw = 0n;

  for (let i = 0; i < 10; i += 1) {
    if (offset >= end) {
      truncated(start);
    }
    const byte = bytes[offset]!;
    offset += 1;

    if (i === 9) {
      if ((byte & 0x80) !== 0) {
        tooLong(start);
      }
      const payload = byte & 0x7f;
      const signExtension = payload & 0x7e;
      if ((payload & 0x01) === 0 ? signExtension !== 0 : signExtension !== 0x7e) {
        overflow(start);
      }
    }

    raw |= BigInt(byte & 0x7f) << BigInt(7 * i);
    if ((byte & 0x80) === 0) {
      const bits = 7 * (i + 1);
      if ((byte & 0x40) !== 0) {
        raw -= 1n << BigInt(bits);
      }
      if (raw < -9223372036854775808n || raw > 9223372036854775807n) {
        overflow(start);
      }
      compareEncoding(bytes, start, offset, encodedSigned(raw));
      return { value: raw, bytesRead: offset - start };
    }
  }

  return tooLong(start);
}

export function encodeUnsignedLeb12832(value: number): Uint8Array {
  if (!Number.isInteger(value) || value < 0 || value > 0xffffffff) {
    throw new RangeError("u32 LEB128 value must be an integer in [0, 2^32 - 1]");
  }
  return Uint8Array.from(encodedUnsigned(BigInt(value)));
}

export function encodeSignedLeb12832(value: number): Uint8Array {
  if (!Number.isInteger(value) || value < -2147483648 || value > 2147483647) {
    throw new RangeError("s32 LEB128 value must be an integer in [-2^31, 2^31 - 1]");
  }
  return Uint8Array.from(encodedSigned(BigInt(value)));
}

export function encodeUnsignedLeb12864(value: bigint): Uint8Array {
  if (value < 0n || value > 0xffffffffffffffffn) {
    throw new RangeError("u64 LEB128 value must be in [0, 2^64 - 1]");
  }
  return Uint8Array.from(encodedUnsigned(value));
}

export function encodeSignedLeb12864(value: bigint): Uint8Array {
  if (value < -9223372036854775808n || value > 9223372036854775807n) {
    throw new RangeError("s64 LEB128 value must be in [-2^63, 2^63 - 1]");
  }
  return Uint8Array.from(encodedSigned(value));
}
