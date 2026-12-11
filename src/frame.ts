import { readFrameRemainingLength } from './varint.ts';
import { validateFixedHeader, type FrameInfo } from './packet-types.ts';

export function inspectFrame(
  data: Uint8Array,
  packetStart: number,
  availableEnd: number,
  baseOffset: number,
): FrameInfo | null {
  if (packetStart >= availableEnd) return null;

  const fixedByteIndex = packetStart;
  const fixedByteOffset = baseOffset + fixedByteIndex;
  const fixedByte = data[fixedByteIndex];
  const typeCode = (fixedByte >> 4) & 0x0f;
  const flags = fixedByte & 0x0f;
  validateFixedHeader(typeCode, flags, fixedByteOffset, baseOffset + packetStart);

  const remainingStart = packetStart + 1;
  const remaining = readFrameRemainingLength(
    data,
    remainingStart,
    availableEnd,
    baseOffset,
    baseOffset + packetStart,
  );
  if (!remaining || !remaining.complete) return null;

  return {
    packetStart,
    fixedByteIndex,
    fixedByteOffset,
    fixedByte,
    typeCode,
    flags,
    remainingLength: remaining.value,
    remainingLengthOffset: baseOffset + remainingStart,
    remainingLengthEncodedLength: remaining.encodedLength,
    headerLength: 1 + remaining.encodedLength,
  };
}
