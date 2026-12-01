import { fail } from "./errors.ts";
import {
  decodeSignedLeb12832,
  decodeSignedLeb12864,
  decodeUnsignedLeb12832,
  decodeUnsignedLeb12864,
} from "./leb128.ts";

const utf8Decoder = new TextDecoder("utf-8", { fatal: true });

export class ByteReader {
  readonly bytes: Uint8Array;
  readonly end: number;
  position: number;

  constructor(bytes: Uint8Array, start = 0, end = bytes.length) {
    if (start < 0 || end < start || end > bytes.length) {
      throw new RangeError("invalid ByteReader bounds");
    }
    this.bytes = bytes;
    this.position = start;
    this.end = end;
  }

  get remaining(): number {
    return this.end - this.position;
  }

  hasRemaining(): boolean {
    return this.position < this.end;
  }

  readU8(what = "byte"): number {
    if (this.position >= this.end) {
      fail("TRUNCATED", `truncated ${what}`, this.position);
    }
    const value = this.bytes[this.position]!;
    this.position += 1;
    return value;
  }

  readBytes(length: number, what = "payload"): Uint8Array {
    if (!Number.isInteger(length) || length < 0 || length > this.remaining) {
      fail("TRUNCATED", `truncated ${what}`, this.position);
    }
    const start = this.position;
    this.position += length;
    return this.bytes.subarray(start, this.position);
  }

  readSubReader(length: number, what = "section"): ByteReader {
    if (!Number.isInteger(length) || length < 0 || length > this.remaining) {
      fail("TRUNCATED", `truncated ${what}`, this.position);
    }
    const start = this.position;
    this.position += length;
    return new ByteReader(this.bytes, start, start + length);
  }

  readU32(what = "u32"): number {
    try {
      const result = decodeUnsignedLeb12832(this.bytes, this.position, this.end);
      this.position += result.bytesRead;
      return result.value;
    } catch (error) {
      if (error instanceof Error && "offset" in error) {
        throw error;
      }
      fail("LEB_INVALID", `invalid ${what}`, this.position);
    }
  }

  readS32(what = "s32"): number {
    try {
      const result = decodeSignedLeb12832(this.bytes, this.position, this.end);
      this.position += result.bytesRead;
      return result.value;
    } catch (error) {
      if (error instanceof Error && "offset" in error) {
        throw error;
      }
      fail("LEB_INVALID", `invalid ${what}`, this.position);
    }
  }

  readU64(what = "u64"): bigint {
    try {
      const result = decodeUnsignedLeb12864(this.bytes, this.position, this.end);
      this.position += result.bytesRead;
      return result.value;
    } catch (error) {
      if (error instanceof Error && "offset" in error) {
        throw error;
      }
      fail("LEB_INVALID", `invalid ${what}`, this.position);
    }
  }

  readS64(what = "s64"): bigint {
    try {
      const result = decodeSignedLeb12864(this.bytes, this.position, this.end);
      this.position += result.bytesRead;
      return result.value;
    } catch (error) {
      if (error instanceof Error && "offset" in error) {
        throw error;
      }
      fail("LEB_INVALID", `invalid ${what}`, this.position);
    }
  }

  readName(what = "name"): string {
    const length = this.readU32(`${what} length`);
    const bytes = this.readBytes(length, what);
    try {
      return utf8Decoder.decode(bytes);
    } catch {
      fail("INVALID_UTF8", `${what} is not valid UTF-8`, this.position - length);
    }
  }

  skipRemaining(): void {
    this.position = this.end;
  }

  finish(what = "section"): void {
    if (this.remaining !== 0) {
      fail("TRAILING_BYTES", `${what} has ${this.remaining} trailing byte(s)`, this.position);
    }
  }
}
