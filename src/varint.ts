import { ProtocolError } from './errors.ts';

export const MAX_VARIABLE_BYTE_INTEGER = 268_435_455;

export interface VariableByteIntegerRead {
  value: number;
  encodedLength: number;
}

export function canonicalVariableByteIntegerLength(value: number): number {
  if (!Number.isSafeInteger(value) || value < 0) {
    throw new RangeError('Variable Byte Integer value must be a non-negative safe integer');
  }
  if (value === 0) return 1;
  let length = 0;
  let remaining = value;
  while (remaining > 0) {
    length += 1;
    remaining = Math.floor(remaining / 128);
  }
  return length;
}

export function encodeVariableByteInteger(value: number): Uint8Array {
  if (!Number.isInteger(value) || value < 0 || value > MAX_VARIABLE_BYTE_INTEGER) {
    throw new RangeError(`Variable Byte Integer out of range: ${value}`);
  }
  const length = canonicalVariableByteIntegerLength(value);
  const encoded = new Uint8Array(length);
  let remaining = value;
  for (let index = 0; index < length; index += 1) {
    const group = remaining & 0x7f;
    remaining = Math.floor(remaining / 128);
    encoded[index] = group | (index < length - 1 ? 0x80 : 0);
  }
  return encoded;
}

export function decodeVariableByteIntegerAt(
  bytes: Uint8Array,
  start: number,
  end: number,
  baseOffset: number,
  field: string,
  packetStart?: number,
): VariableByteIntegerRead {
  let value = 0;

  for (let index = 0; index < 4; index += 1) {
    const byteIndex = start + index;
    if (byteIndex >= end) {
      throw new ProtocolError(`Truncated Variable Byte Integer in ${field}`, {
        offset: baseOffset + end,
        code: 'truncated-field',
        field,
        packetStart,
      });
    }

    const byte = bytes[byteIndex];
    value += (byte & 0x7f) << (7 * index);

    if ((byte & 0x80) === 0) {
      const encodedLength = index + 1;
      const canonicalLength = canonicalVariableByteIntegerLength(value);
      if (encodedLength !== canonicalLength) {
        const lastByteOffset = baseOffset + start + encodedLength - 1;
        throw new ProtocolError(
          `Non-canonical Variable Byte Integer in ${field}: ${encodedLength} bytes encode ${value}, canonical length is ${canonicalLength}`,
          {
            offset: lastByteOffset,
            code: 'varint-non-canonical',
            field,
            packetStart,
            expected: canonicalLength,
            actual: encodedLength,
          },
        );
      }
      return { value, encodedLength };
    }
  }

  const fifthByteOffset = baseOffset + start + 4;
  if (start + 4 < end) {
    throw new ProtocolError('Variable Byte Integer exceeds the four-byte limit', {
      offset: fifthByteOffset,
      code: 'varint-too-long',
      field,
      packetStart,
      expected: 'at most 4 bytes',
      actual: 5,
    });
  }

  throw new ProtocolError(`Truncated overlong Variable Byte Integer in ${field}`, {
    offset: baseOffset + end,
    code: 'varint-too-long',
    field,
    packetStart,
    expected: 'terminating byte within four bytes',
  });
}

export interface FrameRemainingLengthRead extends VariableByteIntegerRead {
  complete: boolean;
}

export function readFrameRemainingLength(
  bytes: Uint8Array,
  start: number,
  availableEnd: number,
  baseOffset: number,
  packetStart: number,
): FrameRemainingLengthRead | null {
  let value = 0;

  for (let index = 0; index < 4; index += 1) {
    const byteIndex = start + index;
    if (byteIndex >= availableEnd) return null;

    const byte = bytes[byteIndex];
    value += (byte & 0x7f) << (7 * index);

    if ((byte & 0x80) === 0) {
      const encodedLength = index + 1;
      const canonicalLength = canonicalVariableByteIntegerLength(value);
      if (encodedLength !== canonicalLength) {
        throw new ProtocolError(
          `Non-canonical Remaining Length encoding: ${encodedLength} bytes encode ${value}, canonical length is ${canonicalLength}`,
          {
            offset: baseOffset + start + encodedLength - 1,
            code: 'varint-non-canonical',
            field: 'remainingLength',
            packetStart,
            expected: canonicalLength,
            actual: encodedLength,
          },
        );
      }
      if (value > MAX_VARIABLE_BYTE_INTEGER) {
        throw new ProtocolError(`Remaining Length ${value} exceeds maximum ${MAX_VARIABLE_BYTE_INTEGER}`, {
          offset: baseOffset + start + encodedLength - 1,
          code: 'packet-length-mismatch',
          field: 'remainingLength',
          packetStart,
        });
      }
      return { value, encodedLength, complete: true };
    }
  }

  if (start + 4 < availableEnd) {
    throw new ProtocolError('Remaining Length exceeds the four-byte limit', {
      offset: baseOffset + start + 4,
      code: 'varint-too-long',
      field: 'remainingLength',
      packetStart,
      expected: 'at most 4 bytes',
      actual: 5,
    });
  }

  return null;
}
