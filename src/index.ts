/**
 * A strict, zero-dependency MessagePack stream decoder.
 *
 * The decoder accepts arbitrary chunk boundaries. Complete top-level values are
 * returned from push() as soon as they are available. Structural state is kept
 * between pushes, so a payload split over thousands of chunks is only inspected
 * once.
 */

export type ByteChunk =
  | Uint8Array
  | ArrayBuffer
  | ArrayBufferView
  | readonly number[];

export type TimestampMode = "date" | "raw" | "timestamp";
export type MapMode = "map" | "object";

export interface MessagePackTimestamp {
  seconds: number;
  nanoseconds: number;
}

export interface MessagePackExtension {
  type: number;
  data: Uint8Array;
}

export interface DecodeEvent<T = unknown> {
  type: "value";
  value: T;
  offset: number;
  endOffset: number;
  depth: number;
}

export interface DecoderOptions {
  /** Maximum container nesting depth. Defaults to 512. */
  maxDepth?: number;
  maxNestingDepth?: number;
  depthLimit?: number;
  maxStringLength?: number;
  maxBinaryLength?: number;
  maxExtensionLength?: number;
  maxArrayLength?: number;
  maxMapLength?: number;
  /** Applies to strings, binary values, extensions, arrays and maps. */
  maxLength?: number;
  /** "map" (default) preserves arbitrary keys; "object" stringifies keys. */
  mapType?: MapMode;
  mapsAsObjects?: boolean;
  useMap?: boolean;
  /** Timestamp extension output. Defaults to Date. */
  timestamp?: TimestampMode;
  timestampMode?: TimestampMode;
  /** Return bigint for the two 64-bit integer markers even when safe. */
  useBigInt64?: boolean;
  bigInt64?: boolean;
  /** Return a copied Uint8Array, rather than a view into decoder storage. */
  copyBinary?: boolean;
  onValue?: (value: unknown, event: DecodeEvent) => void;
  onEvent?: (event: DecodeEvent) => void;
}

export type DecodeErrorCode =
  | "RESERVED_BYTE"
  | "INVALID_UTF8"
  | "MAX_DEPTH_EXCEEDED"
  | "TRUNCATED"
  | "LENGTH_LIMIT_EXCEEDED"
  | "INVALID_TIMESTAMP"
  | "INVALID_INPUT"
  | "DECODER_CLOSED"
  | "TRAILING_BYTES"
  | "MULTIPLE_VALUES";

export class MessagePackDecodeError extends Error {
  readonly offset: number;
  readonly byteOffset: number;
  readonly code: DecodeErrorCode;

  constructor(message: string, offset: number, code: DecodeErrorCode) {
    super(message);
    this.name = "MessagePackDecodeError";
    this.offset = offset;
    this.byteOffset = offset;
    this.code = code;
  }
}

export class ReservedByteError extends MessagePackDecodeError {
  readonly marker = 0xc1;

  constructor(offset: number) {
    super(
      `Reserved MessagePack marker 0xc1 at byte offset ${offset}`,
      offset,
      "RESERVED_BYTE",
    );
    this.name = "ReservedByteError";
  }
}

export class InvalidUTF8Error extends MessagePackDecodeError {
  readonly sequenceOffset: number;

  constructor(offset: number, sequenceOffset: number) {
    super(
      `Invalid UTF-8 sequence at byte offset ${offset}`,
      offset,
      "INVALID_UTF8",
    );
    this.name = "InvalidUTF8Error";
    this.sequenceOffset = sequenceOffset;
  }
}

export class MaxDepthError extends MessagePackDecodeError {
  readonly maxDepth: number;
  readonly depth: number;

  constructor(offset: number, depth: number, maxDepth: number) {
    super(
      `MessagePack nesting depth ${depth} exceeds limit ${maxDepth} at byte offset ${offset}`,
      offset,
      "MAX_DEPTH_EXCEEDED",
    );
    this.name = "MaxDepthError";
    this.depth = depth;
    this.maxDepth = maxDepth;
  }
}

export class TruncatedError extends MessagePackDecodeError {
  readonly expectedBytes: number;

  constructor(offset: number, expectedBytes = 1, detail = "incomplete value") {
    super(
      `Truncated MessagePack stream at byte offset ${offset}: ${detail}`,
      offset,
      "TRUNCATED",
    );
    this.name = "TruncatedError";
    this.expectedBytes = expectedBytes;
  }
}

export class LengthLimitError extends MessagePackDecodeError {
  readonly length: number;
  readonly maxLength: number;

  constructor(
    offset: number,
    length: number,
    maxLength: number,
    kind: string,
  ) {
    super(
      `${kind} length ${length} exceeds limit ${maxLength} at byte offset ${offset}`,
      offset,
      "LENGTH_LIMIT_EXCEEDED",
    );
    this.name = "LengthLimitError";
    this.length = length;
    this.maxLength = maxLength;
  }
}

export class InvalidTimestampError extends MessagePackDecodeError {
  constructor(offset: number, detail: string) {
    super(
      `Invalid MessagePack timestamp at byte offset ${offset}: ${detail}`,
      offset,
      "INVALID_TIMESTAMP",
    );
    this.name = "InvalidTimestampError";
  }
}

export class DecoderClosedError extends MessagePackDecodeError {
  constructor(offset: number) {
    super(
      `Cannot feed data after end() at byte offset ${offset}`,
      offset,
      "DECODER_CLOSED",
    );
    this.name = "DecoderClosedError";
  }
}

export { MessagePackDecodeError as DecodeError };
export { InvalidUTF8Error as UTF8Error };
export { MaxDepthError as DepthError };
export { ReservedByteError as ReservedMarkerError };

interface NormalizedOptions {
  maxDepth: number;
  maxStringLength: number;
  maxBinaryLength: number;
  maxExtensionLength: number;
  maxArrayLength: number;
  maxMapLength: number;
  mapMode: MapMode;
  timestampMode: TimestampMode;
  useBigInt64: boolean;
  copyBinary: boolean;
  onValue?: (value: unknown, event: DecodeEvent) => void;
  onEvent?: (event: DecodeEvent) => void;
}

interface ArrayFrame {
  kind: 0;
  value: unknown[];
  remaining: number;
  start: number;
  depth: number;
}

interface MapFrame {
  kind: 1;
  value: Map<unknown, unknown> | Record<string, unknown>;
  remaining: number;
  start: number;
  depth: number;
  hasKey: boolean;
  key: unknown;
}

type Frame = ArrayFrame | MapFrame;

const MAX_SAFE = Number.MAX_SAFE_INTEGER;
const MIN_SAFE = Number.MIN_SAFE_INTEGER;
const TWO_32 = 4294967296;
const TWO_64 = 18446744073709551616;

function finiteLimit(value: number | undefined, fallback: number): number {
  if (value === undefined) return fallback;
  if (value === Infinity) return Infinity;
  if (typeof value !== "number" || !Number.isFinite(value) || value < 0) {
    throw new RangeError("Length and depth limits must be non-negative numbers");
  }
  return Math.floor(value);
}

function normalizeOptions(options?: DecoderOptions | number): NormalizedOptions {
  if (typeof options === "number") {
    return {
      maxDepth: finiteLimit(options, 512),
      maxStringLength: Infinity,
      maxBinaryLength: Infinity,
      maxExtensionLength: Infinity,
      maxArrayLength: Infinity,
      maxMapLength: Infinity,
      mapMode: "map",
      timestampMode: "date",
      useBigInt64: false,
      copyBinary: true,
    };
  }

  const opts = options ?? {};
  const maxDepth = finiteLimit(
    opts.maxDepth ?? opts.maxNestingDepth ?? opts.depthLimit,
    512,
  );
  if (maxDepth < 1) {
    throw new RangeError("maxDepth must be at least 1");
  }

  const maxLength = finiteLimit(opts.maxLength, Infinity);
  let mapMode: MapMode = opts.mapType ?? "map";
  if (opts.mapsAsObjects === true) mapMode = "object";
  if (opts.useMap === false) mapMode = "object";
  if (mapMode !== "map" && mapMode !== "object") {
    throw new TypeError('mapType must be either "map" or "object"');
  }

  const timestampMode =
    opts.timestampMode ?? opts.timestamp ?? "date";
  if (
    timestampMode !== "date" &&
    timestampMode !== "raw" &&
    timestampMode !== "timestamp"
  ) {
    throw new TypeError(
      'timestamp mode must be "date", "raw", or "timestamp"',
    );
  }

  return {
    maxDepth,
    maxStringLength: finiteLimit(
      opts.maxStringLength,
      maxLength,
    ),
    maxBinaryLength: finiteLimit(
      opts.maxBinaryLength,
      maxLength,
    ),
    maxExtensionLength: finiteLimit(
      opts.maxExtensionLength,
      maxLength,
    ),
    maxArrayLength: finiteLimit(opts.maxArrayLength, maxLength),
    maxMapLength: finiteLimit(opts.maxMapLength, maxLength),
    mapMode,
    timestampMode,
    useBigInt64: opts.useBigInt64 === true || opts.bigInt64 === true,
    copyBinary: opts.copyBinary !== false,
    onValue: opts.onValue,
    onEvent: opts.onEvent,
  };
}

function toBytes(chunk: ByteChunk): Uint8Array {
  if (chunk instanceof Uint8Array) return chunk;
  if (chunk instanceof ArrayBuffer) return new Uint8Array(chunk);
  if (ArrayBuffer.isView(chunk)) {
    return new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength);
  }
  if (Array.isArray(chunk)) return Uint8Array.from(chunk);
  throw new TypeError(
    "Chunks must be Uint8Array, ArrayBuffer, ArrayBufferView, or number[]",
  );
}

/**
 * Find the first bad byte in a complete UTF-8 payload.
 * This is only called after the native fatal decoder rejects a value.
 */
function firstInvalidUTF8Offset(
  bytes: Uint8Array,
  start: number,
  end: number,
): number | null {
  let i = start;
  while (i < end) {
    const b0 = bytes[i];
    if (b0 <= 0x7f) {
      i++;
      continue;
    }

    if (b0 >= 0xc2 && b0 <= 0xdf) {
      if (i + 1 >= end) return end;
      const b1 = bytes[i + 1];
      if (b1 < 0x80 || b1 > 0xbf) return i + 1;
      i += 2;
      continue;
    }

    if (b0 >= 0xe0 && b0 <= 0xef) {
      if (i + 1 >= end) return end;
      const b1 = bytes[i + 1];
      if (b1 < 0x80 || b1 > 0xbf) return i + 1;
      if (b0 === 0xe0 && b1 < 0xa0) return i + 1;
      if (b0 === 0xed && b1 > 0x9f) return i + 1;
      if (i + 2 >= end) return end;
      const b2 = bytes[i + 2];
      if (b2 < 0x80 || b2 > 0xbf) return i + 2;
      i += 3;
      continue;
    }

    if (b0 >= 0xf0 && b0 <= 0xf4) {
      if (i + 1 >= end) return end;
      const b1 = bytes[i + 1];
      if (b1 < 0x80 || b1 > 0xbf) return i + 1;
      if (b0 === 0xf0 && b1 < 0x90) return i + 1;
      if (b0 === 0xf4 && b1 > 0x8f) return i + 1;
      if (i + 2 >= end) return end;
      const b2 = bytes[i + 2];
      if (b2 < 0x80 || b2 > 0xbf) return i + 2;
      if (i + 3 >= end) return end;
      const b3 = bytes[i + 3];
      if (b3 < 0x80 || b3 > 0xbf) return i + 3;
      i += 4;
      continue;
    }

    return i;
  }
  return null;
}

/**
 * Streaming MessagePack decoder.
 *
 * push() may be called with arbitrarily small fragments. Each call returns all
 * top-level values completed by that fragment. end() verifies that no partial
 * length header or payload remains.
 */
export class MessagePackStreamDecoder {
  #buffer: Uint8Array;
  #view: DataView;
  #length: number;
  #position: number;
  #baseOffset: number;
  #frames: Frame[];
  #values: unknown[];
  #events: DecodeEvent[];
  #collectEvents: boolean;
  #finished: boolean;
  #options: NormalizedOptions;
  #textDecoder: TextDecoder;
  #utf8TokenOffset: number;
  #utf8ScannedOffset: number;
  #utf8Need: number;
  #utf8SequenceOffset: number;
  #utf8ContinuationMin: number;
  #utf8ContinuationMax: number;

  constructor(options?: DecoderOptions | number) {
    this.#options = normalizeOptions(options);
    this.#buffer = new Uint8Array(1024);
    this.#view = new DataView(this.#buffer.buffer);
    this.#length = 0;
    this.#position = 0;
    this.#baseOffset = 0;
    this.#frames = [];
    this.#values = [];
    this.#events = [];
    this.#collectEvents = false;
    this.#finished = false;
    this.#utf8TokenOffset = -1;
    this.#utf8ScannedOffset = 0;
    this.#utf8Need = 0;
    this.#utf8SequenceOffset = -1;
    this.#utf8ContinuationMin = 0x80;
    this.#utf8ContinuationMax = 0xbf;
    this.#textDecoder = new TextDecoder("utf-8", {
      fatal: true,
      ignoreBOM: true,
    });
  }

  /** Absolute offset of the first byte not yet consumed by the parser. */
  get offset(): number {
    return this.#baseOffset + this.#position;
  }

  /** Number of bytes retained for a currently incomplete token. */
  get bufferedBytes(): number {
    return this.#length - this.#position;
  }

  get depth(): number {
    return this.#frames.length;
  }

  get done(): boolean {
    return this.#finished;
  }

  /**
   * Feed one or more chunks and return all top-level values that became
   * complete. Values are returned in stream order.
   */
  push(...chunks: ByteChunk[]): unknown[] {
    const values = this.#feed(chunks, false);
    this.#events = [];
    return values;
  }

  append(...chunks: ByteChunk[]): unknown[] {
    return this.push(...chunks);
  }

  ingest(...chunks: ByteChunk[]): unknown[] {
    return this.push(...chunks);
  }

  process(...chunks: ByteChunk[]): unknown[] {
    return this.push(...chunks);
  }

  #feed(chunks: ByteChunk[], collectEvents: boolean): unknown[] {
    if (this.#finished) {
      throw new DecoderClosedError(this.offset);
    }
    this.#collectEvents = collectEvents;
    for (const chunk of chunks) {
      const bytes = toBytes(chunk);
      if (bytes.byteLength !== 0) {
        this.#append(bytes);
        this.#drain();
      }
    }
    const result = this.#values;
    this.#values = [];
    return result;
  }

  feed(...chunks: ByteChunk[]): unknown[] {
    return this.push(...chunks);
  }

  write(...chunks: ByteChunk[]): unknown[] {
    return this.push(...chunks);
  }

  decode(...chunks: ByteChunk[]): unknown[] {
    return this.push(...chunks);
  }

  /** Like push(), but returns value events with absolute byte offsets. */
  pushEvents(...chunks: ByteChunk[]): DecodeEvent[] {
    this.#feed(chunks, true);
    const result = this.#events;
    this.#events = [];
    return result;
  }

  feedEvents(...chunks: ByteChunk[]): DecodeEvent[] {
    return this.pushEvents(...chunks);
  }

  /**
   * Finish the stream. Throws TruncatedError if a token, length header, payload
   * or open container is incomplete. Calling end() twice is harmless.
   */
  end(): this {
    if (this.#finished) return this;
    this.#drain();
    if (this.#frames.length !== 0 || this.#position !== this.#length) {
      const at = this.#baseOffset + this.#length;
      const where =
        this.#frames.length !== 0
          ? `unclosed ${this.#frames[this.#frames.length - 1].kind === 0 ? "array" : "map"}`
          : "incomplete token or payload";
      throw new TruncatedError(at, 1, where);
    }
    this.#finished = true;
    return this;
  }

  finish(): this {
    return this.end();
  }

  flush(): this {
    return this.end();
  }

  close(): this {
    return this.end();
  }

  reset(): this {
    this.#length = 0;
    this.#position = 0;
    this.#baseOffset = 0;
    this.#frames = [];
    this.#values = [];
    this.#events = [];
    this.#collectEvents = false;
    this.#finished = false;
    this.#utf8TokenOffset = -1;
    this.#utf8ScannedOffset = 0;
    this.#utf8Need = 0;
    this.#utf8SequenceOffset = -1;
    this.#utf8ContinuationMin = 0x80;
    this.#utf8ContinuationMax = 0xbf;
    if (this.#buffer.length > 65536) {
      this.#buffer = new Uint8Array(1024);
      this.#view = new DataView(this.#buffer.buffer);
    }
    return this;
  }

  #append(bytes: Uint8Array): void {
    this.#ensureCapacity(this.#length + bytes.byteLength);
    this.#buffer.set(bytes, this.#length);
    this.#length += bytes.byteLength;
  }

  #ensureCapacity(required: number): void {
    if (required <= this.#buffer.length) return;
    if (this.#position > 0) this.#compact();
    if (required <= this.#buffer.length) return;

    let capacity = this.#buffer.length;
    while (capacity < required) {
      capacity *= 2;
      if (capacity > 0x7fffffff) {
        capacity = required;
        break;
      }
    }
    const next = new Uint8Array(capacity);
    next.set(this.#buffer.subarray(0, this.#length));
    this.#buffer = next;
    this.#view = new DataView(next.buffer);
  }

  #compact(): void {
    if (this.#position === 0) return;
    const remaining = this.#length - this.#position;
    if (remaining > 0) {
      this.#buffer.copyWithin(0, this.#position, this.#length);
    }
    this.#baseOffset += this.#position;
    this.#length = remaining;
    this.#position = 0;
  }

  #reclaim(): void {
    if (this.#position === this.#length) {
      this.#baseOffset += this.#length;
      this.#length = 0;
      this.#position = 0;
      if (this.#buffer.length > 1048576) {
        this.#buffer = new Uint8Array(65536);
        this.#view = new DataView(this.#buffer.buffer);
      }
      return;
    }
    if (
      this.#position > 65536 &&
      this.#position >= this.#length - this.#position
    ) {
      this.#compact();
    }
  }

  #emit(value: unknown, start: number, depth: number): void {
    this.#values.push(value);

    const onValue = this.#options.onValue;
    const onEvent = this.#options.onEvent;
    if (this.#collectEvents || onValue !== undefined || onEvent !== undefined) {
      const event: DecodeEvent = {
        type: "value",
        value,
        offset: start,
        endOffset: this.#baseOffset + this.#position,
        depth,
      };
      if (this.#collectEvents) this.#events.push(event);
      if (onValue !== undefined) onValue(value, event);
      if (onEvent !== undefined) onEvent(event);
    }
  }

  #accept(value: unknown, start: number, depth: number): void {
    let completedValue = value;
    let completedStart = start;
    let completedDepth = depth;

    for (;;) {
      const frame = this.#frames[this.#frames.length - 1];
      if (frame === undefined) {
        this.#emit(completedValue, completedStart, completedDepth);
        return;
      }

      if (frame.kind === 0) {
        frame.value.push(completedValue);
      } else if (!frame.hasKey) {
        frame.key = completedValue;
        frame.hasKey = true;
      } else {
        this.#putMapKey(frame.value, frame.key, completedValue);
        frame.hasKey = false;
      }

      frame.remaining--;
      if (frame.remaining !== 0) return;

      this.#frames.pop();
      completedValue = frame.value;
      completedStart = frame.start;
      completedDepth = frame.depth;
    }
  }

  #checkDepth(offset: number): void {
    const depth = this.#frames.length + 1;
    if (depth > this.#options.maxDepth) {
      throw new MaxDepthError(offset, depth, this.#options.maxDepth);
    }
  }

  #newMap(): Map<unknown, unknown> | Record<string, unknown> {
    return this.#options.mapMode === "map" ? new Map() : {};
  }

  #putMapKey(
    target: Map<unknown, unknown> | Record<string, unknown>,
    key: unknown,
    value: unknown,
  ): void {
    if (target instanceof Map) {
      target.set(key, value);
    } else {
      Object.defineProperty(target, String(key), {
        value,
        writable: true,
        enumerable: true,
        configurable: true,
      });
    }
  }

  #startArray(count: number, start: number, position: number): void {
    this.#checkDepth(start);
    if (count > this.#options.maxArrayLength) {
      throw new LengthLimitError(
        start,
        count,
        this.#options.maxArrayLength,
        "array",
      );
    }
    this.#position = position;
    const depth = this.#frames.length + 1;
    if (count === 0) {
      this.#accept([], start, depth);
      return;
    }
    this.#frames.push({
      kind: 0,
      value: [],
      remaining: count,
      start,
      depth,
    });
  }

  #startMap(count: number, start: number, position: number): void {
    this.#checkDepth(start);
    if (count > this.#options.maxMapLength) {
      throw new LengthLimitError(
        start,
        count,
        this.#options.maxMapLength,
        "map",
      );
    }
    this.#position = position;
    const depth = this.#frames.length + 1;
    if (count === 0) {
      this.#accept(this.#newMap(), start, depth);
      return;
    }
    const value =
      this.#options.mapMode === "map"
        ? new Map<unknown, unknown>()
        : ({} as Record<string, unknown>);
    this.#frames.push({
      kind: 1,
      value,
      remaining: count * 2,
      start,
      depth,
      hasKey: false,
      key: undefined,
    });
  }

  #decodeString(
    payloadStart: number,
    payloadEnd: number,
    sequenceOffset: number,
  ): string {
    try {
      return this.#textDecoder.decode(
        this.#buffer.subarray(payloadStart, payloadEnd),
      );
    } catch {
      const invalid = firstInvalidUTF8Offset(
        this.#buffer,
        payloadStart,
        payloadEnd,
      );
      throw new InvalidUTF8Error(
        invalid === null
          ? sequenceOffset
          : this.#baseOffset + invalid,
        sequenceOffset,
      );
    }
  }

  /**
   * Validate bytes that have arrived for an incomplete string. The state is
   * retained between pushes, so each byte is visited only once while waiting
   * for a long payload.
   */
  #validateUTF8Prefix(
    tokenOffset: number,
    payloadStart: number,
    payloadEnd: number,
  ): void {
    const availableEnd = Math.min(payloadEnd, this.#length);
    if (availableEnd <= payloadStart) return;

    if (this.#utf8TokenOffset !== tokenOffset) {
      this.#utf8TokenOffset = tokenOffset;
      this.#utf8ScannedOffset = this.#baseOffset + payloadStart;
      this.#utf8Need = 0;
      this.#utf8SequenceOffset = -1;
      this.#utf8ContinuationMin = 0x80;
      this.#utf8ContinuationMax = 0xbf;
    }

    let index = Math.max(
      payloadStart,
      this.#utf8ScannedOffset - this.#baseOffset,
    );
    while (index < availableEnd) {
      if (this.#utf8Need !== 0) {
        const absolute = this.#baseOffset + index;
        const byte = this.#buffer[index];
        if (
          byte < this.#utf8ContinuationMin ||
          byte > this.#utf8ContinuationMax
        ) {
          throw new InvalidUTF8Error(
            absolute,
            this.#utf8SequenceOffset,
          );
        }
        this.#utf8Need--;
        this.#utf8ContinuationMin = 0x80;
        this.#utf8ContinuationMax = 0xbf;
        index++;
        this.#utf8ScannedOffset = absolute + 1;
        continue;
      }

      while (index < availableEnd && this.#buffer[index] <= 0x7f) {
        index++;
      }
      this.#utf8ScannedOffset = this.#baseOffset + index;
      if (index >= availableEnd) return;

      const absolute = this.#baseOffset + index;
      const byte = this.#buffer[index];
      this.#utf8SequenceOffset = absolute;
      if (byte >= 0xc2 && byte <= 0xdf) {
        this.#utf8Need = 1;
      } else if (byte >= 0xe0 && byte <= 0xef) {
        this.#utf8Need = 2;
        if (byte === 0xe0) this.#utf8ContinuationMin = 0xa0;
        else if (byte === 0xed) this.#utf8ContinuationMax = 0x9f;
      } else if (byte >= 0xf0 && byte <= 0xf4) {
        this.#utf8Need = 3;
        if (byte === 0xf0) this.#utf8ContinuationMin = 0x90;
        else if (byte === 0xf4) this.#utf8ContinuationMax = 0x8f;
      } else {
        throw new InvalidUTF8Error(absolute, absolute);
      }
      index++;
      this.#utf8ScannedOffset = absolute + 1;
    }
  }

  #readBinary(
    payloadStart: number,
    payloadEnd: number,
  ): Uint8Array {
    if (this.#options.copyBinary) {
      return this.#buffer.slice(payloadStart, payloadEnd);
    }
    return this.#buffer.subarray(payloadStart, payloadEnd);
  }

  #readUint64(position: number): number | bigint {
    const high = this.#view.getUint32(position);
    const low = this.#view.getUint32(position + 4);
    if (this.#options.useBigInt64) {
      return (BigInt(high) << 32n) | BigInt(low);
    }
    if (high < 0x200000) {
      return high * TWO_32 + low;
    }
    return (BigInt(high) << 32n) | BigInt(low);
  }

  #readInt64(position: number): number | bigint {
    const high = this.#view.getUint32(position);
    const low = this.#view.getUint32(position + 4);
    const recovered = (high - TWO_32) * TWO_32 + low;
    if (
      !this.#options.useBigInt64 &&
      recovered >= MIN_SAFE &&
      recovered <= MAX_SAFE
    ) {
      return recovered;
    }
    return BigInt.asIntN(
      64,
      (BigInt(high) << 32n) | BigInt(low),
    );
  }

  #timestamp(
    seconds: number,
    nanoseconds: number,
    offset: number,
  ): unknown {
    if (nanoseconds >= 1_000_000_000) {
      throw new InvalidTimestampError(
        offset,
        `nanoseconds ${nanoseconds} is not below 1e9`,
      );
    }
    const mode = this.#options.timestampMode;
    if (mode === "raw" || mode === "timestamp") {
      return { seconds, nanoseconds };
    }
    const date = new Date(
      seconds * 1000 + Math.floor(nanoseconds / 1_000_000),
    );
    // Date only stores milliseconds. Keep the lossless timestamp components
    // available without changing Date equality or JSON serialization.
    Object.defineProperty(date, "seconds", {
      value: seconds,
      enumerable: false,
    });
    Object.defineProperty(date, "nanoseconds", {
      value: nanoseconds,
      enumerable: false,
    });
    return date;
  }

  #decodeTimestamp(
    dataStart: number,
    dataLength: number,
    offset: number,
  ): unknown {
    if (dataLength === 4) {
      return this.#timestamp(
        this.#view.getUint32(dataStart),
        0,
        offset,
      );
    }
    if (dataLength === 8) {
      const high = this.#view.getUint32(dataStart);
      const low = this.#view.getUint32(dataStart + 4);
      const seconds = high * 4 + (low >>> 30);
      const nanoseconds = low & 0x3fffffff;
      return this.#timestamp(seconds, nanoseconds, offset);
    }
    if (dataLength === 12) {
      const nanoHigh = this.#view.getUint32(dataStart + 4);
      const nanoLow = this.#view.getUint32(dataStart + 8);
      return this.#timestamp(
        this.#view.getUint32(dataStart),
        nanoHigh === 0 ? nanoLow : 1_000_000_000,
        offset,
      );
    }
    throw new InvalidTimestampError(
      offset,
      `extension type -1 has unsupported length ${dataLength}`,
    );
  }

  #drain(): void {
    while (this.#position < this.#length) {
      const tokenStart = this.#position;
      const marker = this.#buffer[tokenStart];
      const tokenOffset = this.#baseOffset + tokenStart;
      const scalarDepth = this.#frames.length + 1;

      // Positive fixint.
      if (marker <= 0x7f) {
        this.#position = tokenStart + 1;
        this.#accept(marker, tokenOffset, scalarDepth);
        continue;
      }

      // Negative fixint.
      if (marker >= 0xe0) {
        this.#position = tokenStart + 1;
        this.#accept(marker - 256, tokenOffset, scalarDepth);
        continue;
      }

      // Fixstr.
      if (marker >= 0xa0 && marker <= 0xbf) {
        const payloadLength = marker & 0x1f;
        if (payloadLength > this.#options.maxStringLength) {
          throw new LengthLimitError(
            tokenOffset,
            payloadLength,
            this.#options.maxStringLength,
            "string",
          );
        }
        const payloadStart = tokenStart + 1;
        const payloadEnd = payloadStart + payloadLength;
        if (payloadEnd > this.#length) {
          this.#validateUTF8Prefix(
            tokenOffset,
            payloadStart,
            payloadEnd,
          );
          return;
        }
        const value = this.#decodeString(
          payloadStart,
          payloadEnd,
          this.#baseOffset + payloadStart,
        );
        this.#position = payloadEnd;
        this.#accept(value, tokenOffset, scalarDepth);
        continue;
      }

      // Fixarray / fixmap.
      if (marker >= 0x90 && marker <= 0x9f) {
        this.#checkDepth(tokenOffset);
        const count = marker & 0x0f;
        this.#startArray(count, tokenOffset, tokenStart + 1);
        continue;
      }
      if (marker >= 0x80 && marker <= 0x8f) {
        this.#checkDepth(tokenOffset);
        const count = marker & 0x0f;
        this.#startMap(count, tokenOffset, tokenStart + 1);
        continue;
      }

      switch (marker) {
        case 0xc0:
          this.#position = tokenStart + 1;
          this.#accept(null, tokenOffset, scalarDepth);
          continue;

        case 0xc1:
          throw new ReservedByteError(tokenOffset);

        case 0xc2:
          this.#position = tokenStart + 1;
          this.#accept(false, tokenOffset, scalarDepth);
          continue;

        case 0xc3:
          this.#position = tokenStart + 1;
          this.#accept(true, tokenOffset, scalarDepth);
          continue;

        case 0xc4:
        case 0xc5:
        case 0xc6: {
          let headerLength: number;
          let payloadLength: number;
          if (marker === 0xc4) {
            if (tokenStart + 2 > this.#length) return;
            headerLength = 2;
            payloadLength = this.#buffer[tokenStart + 1];
          } else if (marker === 0xc5) {
            if (tokenStart + 3 > this.#length) return;
            headerLength = 3;
            payloadLength = this.#view.getUint16(tokenStart + 1);
          } else {
            if (tokenStart + 5 > this.#length) return;
            headerLength = 5;
            payloadLength = this.#view.getUint32(tokenStart + 1);
          }
          if (payloadLength > this.#options.maxBinaryLength) {
            throw new LengthLimitError(
              tokenOffset,
              payloadLength,
              this.#options.maxBinaryLength,
              "binary",
            );
          }
          const payloadStart = tokenStart + headerLength;
          const payloadEnd = payloadStart + payloadLength;
          if (payloadEnd > this.#length) return;
          const value = this.#readBinary(payloadStart, payloadEnd);
          this.#position = payloadEnd;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xc7:
        case 0xc8:
        case 0xc9: {
          let lengthBytes: number;
          let payloadLength: number;
          if (marker === 0xc7) {
            if (tokenStart + 2 > this.#length) return;
            lengthBytes = 1;
            payloadLength = this.#buffer[tokenStart + 1];
          } else if (marker === 0xc8) {
            if (tokenStart + 3 > this.#length) return;
            lengthBytes = 2;
            payloadLength = this.#view.getUint16(tokenStart + 1);
          } else {
            if (tokenStart + 5 > this.#length) return;
            lengthBytes = 4;
            payloadLength = this.#view.getUint32(tokenStart + 1);
          }
          if (payloadLength > this.#options.maxExtensionLength) {
            throw new LengthLimitError(
              tokenOffset,
              payloadLength,
              this.#options.maxExtensionLength,
              "extension",
            );
          }
          const typePosition = tokenStart + 1 + lengthBytes;
          const payloadStart = typePosition + 1;
          const payloadEnd = payloadStart + payloadLength;
          if (payloadEnd > this.#length) return;
          const extensionType = this.#view.getInt8(typePosition);
          const value =
            extensionType === -1
              ? this.#decodeTimestamp(
                  payloadStart,
                  payloadLength,
                  tokenOffset,
                )
              : {
                  type: extensionType,
                  data: this.#readBinary(payloadStart, payloadEnd),
                };
          this.#position = payloadEnd;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xca: {
          if (tokenStart + 5 > this.#length) return;
          const value = this.#view.getFloat32(tokenStart + 1);
          this.#position = tokenStart + 5;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xcb: {
          if (tokenStart + 9 > this.#length) return;
          const value = this.#view.getFloat64(tokenStart + 1);
          this.#position = tokenStart + 9;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xcc: {
          if (tokenStart + 2 > this.#length) return;
          const value = this.#buffer[tokenStart + 1];
          this.#position = tokenStart + 2;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xcd: {
          if (tokenStart + 3 > this.#length) return;
          const value = this.#view.getUint16(tokenStart + 1);
          this.#position = tokenStart + 3;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xce: {
          if (tokenStart + 5 > this.#length) return;
          const value = this.#view.getUint32(tokenStart + 1);
          this.#position = tokenStart + 5;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xcf: {
          if (tokenStart + 9 > this.#length) return;
          const value = this.#readUint64(tokenStart + 1);
          this.#position = tokenStart + 9;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xd0: {
          if (tokenStart + 2 > this.#length) return;
          const value = this.#view.getInt8(tokenStart + 1);
          this.#position = tokenStart + 2;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xd1: {
          if (tokenStart + 3 > this.#length) return;
          const value = this.#view.getInt16(tokenStart + 1);
          this.#position = tokenStart + 3;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xd2: {
          if (tokenStart + 5 > this.#length) return;
          const value = this.#view.getInt32(tokenStart + 1);
          this.#position = tokenStart + 5;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xd3: {
          if (tokenStart + 9 > this.#length) return;
          const value = this.#readInt64(tokenStart + 1);
          this.#position = tokenStart + 9;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xd4:
        case 0xd5:
        case 0xd6:
        case 0xd7:
        case 0xd8: {
          const payloadLength =
            marker === 0xd4
              ? 1
              : marker === 0xd5
                ? 2
                : marker === 0xd6
                  ? 4
                  : marker === 0xd7
                    ? 8
                    : 16;
          if (payloadLength > this.#options.maxExtensionLength) {
            throw new LengthLimitError(
              tokenOffset,
              payloadLength,
              this.#options.maxExtensionLength,
              "extension",
            );
          }
          const typePosition = tokenStart + 1;
          const payloadStart = tokenStart + 2;
          const payloadEnd = payloadStart + payloadLength;
          if (payloadEnd > this.#length) return;
          const extensionType = this.#view.getInt8(typePosition);
          const value =
            extensionType === -1
              ? this.#decodeTimestamp(
                  payloadStart,
                  payloadLength,
                  tokenOffset,
                )
              : {
                  type: extensionType,
                  data: this.#readBinary(payloadStart, payloadEnd),
                };
          this.#position = payloadEnd;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xd9:
        case 0xda:
        case 0xdb: {
          let headerLength: number;
          let payloadLength: number;
          if (marker === 0xd9) {
            if (tokenStart + 2 > this.#length) return;
            headerLength = 2;
            payloadLength = this.#buffer[tokenStart + 1];
          } else if (marker === 0xda) {
            if (tokenStart + 3 > this.#length) return;
            headerLength = 3;
            payloadLength = this.#view.getUint16(tokenStart + 1);
          } else {
            if (tokenStart + 5 > this.#length) return;
            headerLength = 5;
            payloadLength = this.#view.getUint32(tokenStart + 1);
          }
          if (payloadLength > this.#options.maxStringLength) {
            throw new LengthLimitError(
              tokenOffset,
              payloadLength,
              this.#options.maxStringLength,
              "string",
            );
          }
          const payloadStart = tokenStart + headerLength;
          const payloadEnd = payloadStart + payloadLength;
          if (payloadEnd > this.#length) {
            this.#validateUTF8Prefix(
              tokenOffset,
              payloadStart,
              payloadEnd,
            );
            return;
          }
          const value = this.#decodeString(
            payloadStart,
            payloadEnd,
            this.#baseOffset + payloadStart,
          );
          this.#position = payloadEnd;
          this.#accept(value, tokenOffset, scalarDepth);
          continue;
        }

        case 0xdc: {
          this.#checkDepth(tokenOffset);
          if (tokenStart + 3 > this.#length) return;
          const count = this.#view.getUint16(tokenStart + 1);
          this.#startArray(count, tokenOffset, tokenStart + 3);
          continue;
        }

        case 0xdd: {
          this.#checkDepth(tokenOffset);
          if (tokenStart + 5 > this.#length) return;
          const count = this.#view.getUint32(tokenStart + 1);
          this.#startArray(count, tokenOffset, tokenStart + 5);
          continue;
        }

        case 0xde: {
          this.#checkDepth(tokenOffset);
          if (tokenStart + 3 > this.#length) return;
          const count = this.#view.getUint16(tokenStart + 1);
          this.#startMap(count, tokenOffset, tokenStart + 3);
          continue;
        }

        case 0xdf: {
          this.#checkDepth(tokenOffset);
          if (tokenStart + 5 > this.#length) return;
          const count = this.#view.getUint32(tokenStart + 1);
          this.#startMap(count, tokenOffset, tokenStart + 5);
          continue;
        }
      }

      // Every 0x00-0xff marker is handled above except 0xc1.
      throw new MessagePackDecodeError(
        `Unsupported MessagePack marker 0x${marker.toString(16)} at byte offset ${tokenOffset}`,
        tokenOffset,
        "INVALID_INPUT",
      );
    }

    this.#reclaim();
  }
}

export { MessagePackStreamDecoder as StreamDecoder };
export { MessagePackStreamDecoder as MessagePackDecoder };
export { MessagePackStreamDecoder as StreamingDecoder };
export { MessagePackStreamDecoder as IncrementalDecoder };
export { MessagePackStreamDecoder as MsgPackDecoder };
export { MessagePackStreamDecoder as MsgPackStreamDecoder };
export { MessagePackStreamDecoder as MessagePackParser };
export { MessagePackStreamDecoder as StreamParser };
export { MessagePackStreamDecoder as Unpacker };
export { MessagePackStreamDecoder as Decoder };

export function createStreamDecoder(
  options?: DecoderOptions | number,
): MessagePackStreamDecoder {
  return new MessagePackStreamDecoder(options);
}

export function createDecoder(
  options?: DecoderOptions | number,
): MessagePackStreamDecoder {
  return new MessagePackStreamDecoder(options);
}

/** Decode exactly one top-level value from a complete byte sequence. */
export function decode<T = unknown>(
  data: ByteChunk,
  options?: DecoderOptions | number,
): T {
  const decoder = new MessagePackStreamDecoder(options);
  const values = decoder.push(data);
  decoder.end();
  if (values.length === 0) {
    throw new TruncatedError(0, 1, "empty input");
  }
  if (values.length > 1) {
    throw new MessagePackDecodeError(
      `Expected one top-level value, found ${values.length}`,
      0,
      "MULTIPLE_VALUES",
    );
  }
  return values[0] as T;
}

/** Decode all top-level values from a complete byte sequence. */
export function decodeMulti<T = unknown>(
  data: ByteChunk,
  options?: DecoderOptions | number,
): T[] {
  const decoder = new MessagePackStreamDecoder(options);
  const values = decoder.push(data);
  decoder.end();
  return values as T[];
}

export { decodeMulti as decodeAll };
export { decode as unpack };
export { decode as decodeOne };

function isChunk(value: unknown): value is ByteChunk {
  return (
    value instanceof Uint8Array ||
    value instanceof ArrayBuffer ||
    ArrayBuffer.isView(value) ||
    Array.isArray(value)
  );
}

/** Synchronously consume an iterable of chunks and yield top-level values. */
export function* decodeStream<T = unknown>(
  chunks: Iterable<ByteChunk> | ByteChunk,
  options?: DecoderOptions | number,
): Generator<T> {
  const decoder = new MessagePackStreamDecoder(options);
  if (isChunk(chunks)) {
    for (const value of decoder.push(chunks)) yield value as T;
  } else {
    for (const chunk of chunks) {
      for (const value of decoder.push(chunk)) yield value as T;
    }
  }
  decoder.end();
}

/** Consume chunks from an async iterable and yield top-level values. */
export async function* decodeStreamAsync<T = unknown>(
  chunks: AsyncIterable<ByteChunk> | Iterable<ByteChunk> | ByteChunk,
  options?: DecoderOptions | number,
): AsyncGenerator<T> {
  const decoder = new MessagePackStreamDecoder(options);
  if (isChunk(chunks)) {
    for (const value of decoder.push(chunks)) yield value as T;
  } else if (Symbol.asyncIterator in chunks) {
    for await (const chunk of chunks as AsyncIterable<ByteChunk>) {
      for (const value of decoder.push(chunk)) yield value as T;
    }
  } else {
    for (const chunk of chunks as Iterable<ByteChunk>) {
      for (const value of decoder.push(chunk)) yield value as T;
    }
  }
  decoder.end();
}

export { decodeStream as parseStream };
export { decodeStreamAsync as parseStreamAsync };

/** Yield offset-bearing events, including for nested values? No: top-level only. */
export function* decodeEvents(
  chunks: Iterable<ByteChunk> | ByteChunk,
  options?: DecoderOptions | number,
): Generator<DecodeEvent> {
  const decoder = new MessagePackStreamDecoder(options);
  if (isChunk(chunks)) {
    yield* decoder.pushEvents(chunks);
  } else {
    for (const chunk of chunks) {
      yield* decoder.pushEvents(chunk);
    }
  }
  decoder.end();
}

export async function* decodeEventsAsync(
  chunks: AsyncIterable<ByteChunk> | Iterable<ByteChunk> | ByteChunk,
  options?: DecoderOptions | number,
): AsyncGenerator<DecodeEvent> {
  const decoder = new MessagePackStreamDecoder(options);
  if (isChunk(chunks)) {
    yield* decoder.pushEvents(chunks);
  } else if (Symbol.asyncIterator in chunks) {
    for await (const chunk of chunks as AsyncIterable<ByteChunk>) {
      yield* decoder.pushEvents(chunk);
    }
  } else {
    for (const chunk of chunks as Iterable<ByteChunk>) {
      yield* decoder.pushEvents(chunk);
    }
  }
  decoder.end();
}

export default MessagePackStreamDecoder;
