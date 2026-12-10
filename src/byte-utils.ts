export const CR = 0x0d;
export const LF = 0x0a;
export const SP = 0x20;
export const HT = 0x09;
export const HYPHEN = 0x2d;

export function toUint8Array(
  chunk: Uint8Array | ArrayBuffer | ArrayBufferView,
): Uint8Array {
  if (chunk instanceof Uint8Array) return chunk;
  if (chunk instanceof ArrayBuffer) return new Uint8Array(chunk);
  if (ArrayBuffer.isView(chunk)) {
    return new Uint8Array(
      chunk.buffer,
      chunk.byteOffset,
      chunk.byteLength,
    );
  }
  throw new TypeError('Chunk must be a Uint8Array, ArrayBuffer, or ArrayBufferView');
}

export function concatBytes(parts: readonly Uint8Array[]): Uint8Array {
  let length = 0;
  for (const part of parts) length += part.length;
  const output = new Uint8Array(length);
  let offset = 0;
  for (const part of parts) {
    output.set(part, offset);
    offset += part.length;
  }
  return output;
}

export function decodeLatin1(bytes: Uint8Array): string {
  let output = '';
  for (let index = 0; index < bytes.length; index += 1) {
    output += String.fromCharCode(bytes[index]);
  }
  return output;
}

export function matchLineEnding(bytes: Uint8Array, index: number): number {
  if (index >= bytes.length) return 0;
  if (bytes[index] === CR) {
    if (index + 1 < bytes.length && bytes[index + 1] === LF) return 2;
    return 1;
  }
  if (bytes[index] === LF) return 1;
  return 0;
}

export function isHorizontalWhitespace(byte: number): boolean {
  return byte === SP || byte === HT;
}

export function isBoundaryTailStart(byte: number): boolean {
  return (
    isHorizontalWhitespace(byte) ||
    byte === HYPHEN ||
    byte === CR ||
    byte === LF
  );
}

export function buildKmpPrefix(pattern: Uint8Array): Uint32Array {
  const prefix = new Uint32Array(pattern.length);
  for (let index = 1; index < pattern.length; index += 1) {
    let matched = prefix[index - 1];
    while (matched > 0 && pattern[index] !== pattern[matched]) {
      matched = prefix[matched - 1];
    }
    if (pattern[index] === pattern[matched]) matched += 1;
    prefix[index] = matched;
  }
  return prefix;
}
