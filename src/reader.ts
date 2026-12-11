import { ProtocolError } from './errors.ts';
import { decodeUtf8, type Utf8ViolationCode } from './utf8.ts';
import { decodeVariableByteIntegerAt } from './varint.ts';

export class ByteReader {
  readonly data: Uint8Array;
  readonly baseOffset: number;
  readonly end: number;
  readonly packetStart?: number;
  pos: number;

  constructor(
    data: Uint8Array,
    pos: number,
    end: number,
    baseOffset = 0,
    packetStart?: number,
  ) {
    this.data = data;
    this.pos = pos;
    this.end = end;
    this.baseOffset = baseOffset;
    this.packetStart = packetStart;
  }

  get offset(): number {
    return this.baseOffset + this.pos;
  }

  get remaining(): number {
    return this.end - this.pos;
  }

  private require(count: number, field: string): void {
    if (count < 0 || this.pos + count > this.end) {
      throw new ProtocolError(`Truncated ${field}: need ${count} byte(s), ${this.remaining} available`, {
        offset: this.offset,
        code: 'truncated-field',
        field,
        packetStart: this.packetStart,
        expected: count,
        actual: this.remaining,
      });
    }
  }

  u8(field: string): number {
    this.require(1, field);
    return this.data[this.pos++];
  }

  u16(field: string): number {
    this.require(2, field);
    const value = (this.data[this.pos] << 8) | this.data[this.pos + 1];
    this.pos += 2;
    return value >>> 0;
  }

  u32(field: string): number {
    this.require(4, field);
    const value =
      (this.data[this.pos] * 0x1000000) +
      (this.data[this.pos + 1] << 16) +
      (this.data[this.pos + 2] << 8) +
      this.data[this.pos + 3];
    this.pos += 4;
    return value >>> 0;
  }

  variableByteInteger(field: string): number {
    const read = decodeVariableByteIntegerAt(
      this.data,
      this.pos,
      this.end,
      this.baseOffset,
      field,
      this.packetStart,
    );
    this.pos += read.encodedLength;
    return read.value;
  }

  copyBytes(length: number, field: string): Uint8Array {
    this.require(length, field);
    const result = this.data.slice(this.pos, this.pos + length);
    this.pos += length;
    return result;
  }

  lengthPrefixedBytes(field: string, code: Utf8ViolationCode = 'invalid-utf8'): {
    bytes: Uint8Array;
    value: string;
    lengthOffset: number;
    valueOffset: number;
  } {
    const lengthOffset = this.offset;
    const length = this.u16(`${field}.length`);
    if (length > this.remaining) {
      throw new ProtocolError(`Declared ${field} length ${length} exceeds packet boundary`, {
        offset: lengthOffset,
        code: 'packet-length-mismatch',
        field,
        packetStart: this.packetStart,
        expected: this.remaining,
        actual: length,
      });
    }
    const valueOffset = this.offset;
    const bytes = this.data.slice(this.pos, this.pos + length);
    const value = decodeUtf8(
      this.data,
      this.pos,
      this.pos + length,
      this.baseOffset,
      field,
      code,
    );
    this.pos += length;
    return { bytes, value, lengthOffset, valueOffset };
  }

  binaryData(field: string): Uint8Array {
    const lengthOffset = this.offset;
    const length = this.u16(`${field}.length`);
    if (length > this.remaining) {
      throw new ProtocolError(`Declared ${field} length ${length} exceeds packet boundary`, {
        offset: lengthOffset,
        code: 'packet-length-mismatch',
        field,
        packetStart: this.packetStart,
        expected: this.remaining,
        actual: length,
      });
    }
    return this.copyBytes(length, field);
  }
}
