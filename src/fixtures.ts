const encoder = new TextEncoder();

export function bytesOf(value: string | Uint8Array): Uint8Array {
  return typeof value === 'string' ? encoder.encode(value) : value;
}

export function concatBytes(parts: readonly Uint8Array[]): Uint8Array {
  const length = parts.reduce((total, part) => total + part.length, 0);
  const output = new Uint8Array(length);
  let offset = 0;
  for (const part of parts) {
    output.set(part, offset);
    offset += part.length;
  }
  return output;
}

export function seededRandom(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let value = state;
    value = Math.imul(value ^ (value >>> 15), value | 1);
    value ^= value + Math.imul(value ^ (value >>> 7), value | 61);
    return ((value ^ (value >>> 14)) >>> 0) / 4294967296;
  };
}

export function splitRandom(
  data: Uint8Array,
  seed: number,
  maximumSize = 64,
): Uint8Array[] {
  const random = seededRandom(seed);
  const chunks: Uint8Array[] = [];
  let offset = 0;
  while (offset < data.length) {
    const size = 1 + Math.floor(random() * maximumSize);
    const end = Math.min(data.length, offset + size);
    chunks.push(data.subarray(offset, end));
    offset = end;
  }
  return chunks;
}

export function makeMultipart(
  boundary: string,
  parts: ReadonlyArray<{
    readonly contentType?: string;
    readonly body: Uint8Array;
  }>,
): Uint8Array {
  const chunks: Uint8Array[] = [bytesOf(`--${boundary}\r\n`)];
  parts.forEach((part, index) => {
    if (part.contentType) {
      chunks.push(bytesOf(`Content-Type: ${part.contentType}\r\n`));
    }
    chunks.push(bytesOf('\r\n'));
    chunks.push(part.body);
    const closing = index === parts.length - 1 ? '--' : '';
    chunks.push(bytesOf(`\r\n--${boundary}${closing}\r\n`));
  });
  return concatBytes(chunks);
}

export interface NestedFixture {
  readonly raw: Uint8Array;
  readonly deepLeaf: Uint8Array;
  readonly deepBinary: Uint8Array;
  readonly innerLeaf: Uint8Array;
  readonly outerLeaf: Uint8Array;
  readonly deepRaw: Uint8Array;
  readonly innerRaw: Uint8Array;
}

export function buildNestedFixture(): NestedFixture {
  const deepLeaf = bytesOf('deep-leaf-value');
  const deepBinary = concatBytes([
    concatBytes(splitRandom(new Uint8Array(4096), 314, 96)),
    bytesOf('\r\n--deep--prefix'),
  ]);
  const deepRaw = makeMultipart('deep', [
    { contentType: 'text/plain', body: deepLeaf },
    { contentType: 'application/octet-stream', body: deepBinary },
  ]);

  const innerLeaf = bytesOf('inner-leaf-value');
  const innerRaw = makeMultipart('inner', [
    {
      contentType: 'multipart/mixed; boundary=deep',
      body: deepRaw,
    },
    { contentType: 'text/plain', body: innerLeaf },
  ]);

  const outerLeaf = bytesOf('outer-leaf-value');
  const raw = makeMultipart('outer', [
    {
      contentType: 'multipart/mixed; boundary=inner',
      body: innerRaw,
    },
    { contentType: 'text/plain', body: outerLeaf },
  ]);

  return {
    raw,
    deepLeaf,
    deepBinary,
    innerLeaf,
    outerLeaf,
    deepRaw,
    innerRaw,
  };
}
