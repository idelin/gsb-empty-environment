import { ProtocolError } from './errors.ts';

export type ChunkInput = Uint8Array | ArrayLike<number> | readonly number[] | number;

export function toUint8Array(chunk: ChunkInput): Uint8Array {
  if (typeof chunk === 'number') {
    return Uint8Array.of(chunk & 0xff);
  }
  if (chunk instanceof Uint8Array) {
    return chunk;
  }
  if (ArrayBuffer.isView(chunk)) {
    return new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength);
  }
  return Uint8Array.from(chunk);
}

export class StreamBuffer {
  private storage: Uint8Array = new Uint8Array(0);
  private validEnd = 0;
  private consumed = 0;
  private baseOffset = 0;

  get data(): Uint8Array {
    return this.storage;
  }

  get readIndex(): number {
    return this.consumed;
  }

  get writeIndex(): number {
    return this.validEnd;
  }

  get absoluteBase(): number {
    return this.baseOffset;
  }

  get pendingLength(): number {
    return this.validEnd - this.consumed;
  }

  absoluteOffsetAt(index: number): number {
    return this.baseOffset + index;
  }

  append(chunk: ChunkInput): void {
    if (typeof chunk === 'number') {
      this.appendByte(chunk);
      return;
    }

    const bytes = toUint8Array(chunk);
    if (bytes.length === 0) return;
    this.ensureCapacity(bytes.length);
    this.storage.set(bytes, this.validEnd);
    this.validEnd += bytes.length;
  }

  appendByte(value: number): void {
    this.ensureCapacity(1);
    this.storage[this.validEnd] = value & 0xff;
    this.validEnd += 1;
  }

  private ensureCapacity(additional: number): void {
    if (this.validEnd + additional <= this.storage.length) return;

    const pending = this.validEnd - this.consumed;
    const capacity = Math.max(64, this.storage.length * 2, pending + additional);
    const next = new Uint8Array(capacity);
    next.set(this.storage.subarray(this.consumed, this.validEnd), 0);
    this.storage = next;
    this.baseOffset += this.consumed;
    this.consumed = 0;
    this.validEnd = pending;
  }

  advanceTo(index: number): void {
    if (index < this.consumed || index > this.validEnd) {
      throw new ProtocolError('Internal stream cursor moved outside buffered data', {
        offset: this.baseOffset + index,
        code: 'stream-ended',
      });
    }
    this.consumed = index;
  }

  compact(): void {
    const pending = this.validEnd - this.consumed;
    if (pending === 0) {
      this.baseOffset += this.consumed;
      this.consumed = 0;
      this.validEnd = 0;
      return;
    }

    if (this.consumed >= 65_536 || this.consumed * 2 >= this.validEnd) {
      this.storage = this.storage.slice(this.consumed, this.validEnd);
      this.baseOffset += this.consumed;
      this.consumed = 0;
      this.validEnd = pending;
    }
  }

  reset(): void {
    this.storage = new Uint8Array(0);
    this.validEnd = 0;
    this.consumed = 0;
    this.baseOffset = 0;
  }

  ensureEnded(): void {
    if (this.pendingLength > 0) {
      throw new ProtocolError('Stream ended while a packet is incomplete', {
        offset: this.baseOffset + this.consumed,
        code: 'stream-ended',
        field: 'packet',
        actual: this.pendingLength,
      });
    }
  }
}
