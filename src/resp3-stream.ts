export const CR = 0x0d;
export const LF = 0x0a;
export const SEMICOLON = 0x3b;

export type Resp3ErrorCode =
  | 'invalid-marker'
  | 'invalid-length-prefix'
  | 'invalid-integer'
  | 'invalid-double'
  | 'invalid-boolean'
  | 'invalid-big-number'
  | 'invalid-verbatim-string'
  | 'invalid-crlf'
  | 'missing-crlf'
  | 'unexpected-end'
  | 'depth-exceeded'
  | 'invalid-stream-chunk'
  | 'parser-failed';

export class Resp3ParseError extends Error {
  readonly offset: number;
  readonly code: Resp3ErrorCode;
  readonly byte: number | undefined;

  constructor(
    message: string,
    options: { offset: number; code: Resp3ErrorCode; byte?: number },
  ) {
    super(`${message} at byte offset ${options.offset}`);
    this.name = 'Resp3ParseError';
    this.offset = options.offset;
    this.code = options.code;
    this.byte = options.byte;
    Object.setPrototypeOf(this, Resp3ParseError.prototype);
  }
}

export interface Resp3StreamParserOptions {
  readonly maxDepth?: number;
}

export type Resp3ValueType =
  | 'simple-string'
  | 'error'
  | 'integer'
  | 'double'
  | 'boolean'
  | 'big-number'
  | 'bulk-string'
  | 'verbatim-string'
  | 'null'
  | 'array'
  | 'map'
  | 'set'
  | 'push'
  | 'attribute'
  | 'streaming-string';

export interface Resp3BinaryValue {
  readonly data: Uint8Array;
  readonly text: string;
}

export interface Resp3SimpleStringValue extends Resp3BinaryValue {
  readonly type: 'simple-string';
}

export interface Resp3ErrorValue extends Resp3BinaryValue {
  readonly type: 'error';
}

export interface Resp3BulkStringValue extends Resp3BinaryValue {
  readonly type: 'bulk-string';
}

export interface Resp3VerbatimStringValue {
  readonly type: 'verbatim-string';
  readonly encoding: string;
  readonly content: Uint8Array;
  readonly data: Uint8Array;
  readonly text: string;
}

export interface Resp3IntegerValue {
  readonly type: 'integer';
  readonly value: bigint;
}

export interface Resp3DoubleValue {
  readonly type: 'double';
  readonly value: number;
  readonly raw: string;
}

export interface Resp3BooleanValue {
  readonly type: 'boolean';
  readonly value: boolean;
}

export interface Resp3BigNumberValue {
  readonly type: 'big-number';
  readonly value: bigint;
  readonly raw: string;
}

export interface Resp3NullValue {
  readonly type: 'null';
  readonly form: 'null-marker' | 'length-minus-one' | 'count-minus-one';
  readonly marker: number;
}

export interface Resp3ArrayValue {
  readonly type: 'array';
  readonly values: readonly Resp3Value[];
}

export interface Resp3MapValue {
  readonly type: 'map';
  readonly entries: readonly (readonly [Resp3Value, Resp3Value])[];
}

export interface Resp3SetValue {
  readonly type: 'set';
  readonly values: readonly Resp3Value[];
}

export interface Resp3PushValue {
  readonly type: 'push';
  readonly values: readonly Resp3Value[];
}

export interface Resp3AttributeValue {
  readonly type: 'attribute';
  readonly entries: readonly (readonly [Resp3Value, Resp3Value])[];
}

export interface Resp3StreamingStringValue {
  readonly type: 'streaming-string';
  readonly chunkCount: number;
  readonly byteLength: number;
}

export type Resp3Value =
  | Resp3SimpleStringValue
  | Resp3ErrorValue
  | Resp3BulkStringValue
  | Resp3VerbatimStringValue
  | Resp3IntegerValue
  | Resp3DoubleValue
  | Resp3BooleanValue
  | Resp3BigNumberValue
  | Resp3NullValue
  | Resp3ArrayValue
  | Resp3MapValue
  | Resp3SetValue
  | Resp3PushValue
  | Resp3AttributeValue
  | Resp3StreamingStringValue;

export interface Resp3DecodedMessage {
  readonly root: Resp3Value;
  readonly attributes?: Resp3AttributeValue;
}

export interface Resp3MessageEvent {
  readonly type: 'message';
  readonly message: Resp3DecodedMessage;
  readonly startOffset: number;
  readonly endOffset: number;
  readonly attributeStartOffset?: number;
  readonly attributeEndOffset?: number;
}

export interface Resp3StreamStartEvent {
  readonly type: 'stream-start';
  readonly streamId: number;
  readonly startOffset: number;
  readonly endOffset: number;
}

export interface Resp3StreamChunkEvent {
  readonly type: 'stream-chunk';
  readonly streamId: number;
  readonly index: number;
  readonly data: Uint8Array;
  readonly startOffset: number;
  readonly dataOffset: number;
  readonly endOffset: number;
}

export interface Resp3StreamEndEvent {
  readonly type: 'stream-end';
  readonly streamId: number;
  readonly startOffset: number;
  readonly endOffset: number;
  readonly chunkCount: number;
  readonly byteLength: number;
}

export type Resp3Event =
  | Resp3MessageEvent
  | Resp3StreamStartEvent
  | Resp3StreamChunkEvent
  | Resp3StreamEndEvent;

type ParserState =
  | 'value-marker'
  | 'header-line'
  | 'header-await-lf'
  | 'payload'
  | 'payload-await-cr'
  | 'payload-await-lf'
  | 'stream-header'
  | 'stream-header-line'
  | 'stream-header-await-lf'
  | 'stream-chunk-payload'
  | 'stream-chunk-await-cr'
  | 'stream-chunk-await-lf';

interface HeaderState {
  readonly marker: number;
  readonly startOffset: number;
  parts: Uint8Array[];
  length: number;
}

interface FixedPayloadState {
  readonly marker: number;
  readonly startOffset: number;
  readonly headerEndOffset: number;
  readonly length: number;
  filled: number;
  readonly buffer: Uint8Array;
}

interface StreamState {
  readonly id: number;
  readonly startOffset: number;
  chunkIndex: number;
  totalBytes: number;
  headerParts: Uint8Array[];
  headerLength: number;
  headerStartOffset: number;
  chunkHeaderStartOffset: number;
  chunkDataOffset: number;
  chunkLength: number;
  chunkFilled: number;
  chunkBuffer: Uint8Array | null;
}

interface ContainerFrame {
  readonly marker: number;
  readonly startOffset: number;
  readonly kind: 'array' | 'map' | 'set' | 'push' | 'attribute';
  readonly expectedValues: number;
  remainingValues: number;
  readonly values: Resp3Value[];
}

const MAX_SAFE_LENGTH = Number.MAX_SAFE_INTEGER;
export const DEFAULT_MAX_DEPTH = 128;
const UTF8_DECODER = new TextDecoder('utf-8', { fatal: false });

function decodeAscii(bytes: Uint8Array): string {
  let result = '';
  for (let index = 0; index < bytes.length; index += 1) {
    result += String.fromCharCode(bytes[index] as number);
  }
  return result;
}

function decodeUtf8(bytes: Uint8Array): string {
  return UTF8_DECODER.decode(bytes);
}

function isDigit(byte: number): boolean {
  return byte >= 0x30 && byte <= 0x39;
}

function markerHex(marker: number): string {
  return `0x${marker.toString(16).padStart(2, '0')}`;
}

export class Resp3StreamParser {
  private readonly maxDepth: number;
  private state: ParserState = 'value-marker';
  private byteOffset = 0;
  private failure: Resp3ParseError | null = null;
  private header: HeaderState | null = null;
  private payload: FixedPayloadState | null = null;
  private stream: StreamState | null = null;
  private stack: ContainerFrame[] = [];
  private pendingAttributes: Resp3AttributeValue | null = null;
  private pendingAttributeRange: { readonly startOffset: number; readonly endOffset: number } | null = null;
  private nextStreamId = 1;

  constructor(options: Resp3StreamParserOptions = {}) {
    const maxDepth = options.maxDepth ?? DEFAULT_MAX_DEPTH;
    if (!Number.isInteger(maxDepth) || maxDepth < 1) {
      throw new RangeError('maxDepth must be a positive integer');
    }
    this.maxDepth = maxDepth;
  }

  get consumedOffset(): number {
    return this.byteOffset;
  }

  get nestingDepth(): number {
    return this.stack.length;
  }

  get hasPendingAttributes(): boolean {
    return this.pendingAttributes !== null;
  }

  push(chunk: Uint8Array): Resp3Event[] {
    if (!(chunk instanceof Uint8Array)) {
      throw new TypeError('Resp3StreamParser.push expects a Uint8Array');
    }
    if (this.failure !== null) {
      throw this.failure;
    }

    const events: Resp3Event[] = [];
    const baseOffset = this.byteOffset;
    const chunkLength = chunk.length;
    let index = 0;

    while (index < chunkLength) {
      switch (this.state) {
        case 'value-marker': {
          const marker = chunk[index] as number;
          if (this.isAggregateMarker(marker) && this.stack.length >= this.maxDepth) {
            this.raise(
              `RESP nesting depth exceeds maxDepth ${this.maxDepth}`,
              baseOffset + index,
              'depth-exceeded',
              marker,
            );
          }
          this.header = {
            marker,
            startOffset: baseOffset + index,
            parts: [],
            length: 0,
          };
          index += 1;
          this.state = 'header-line';
          break;
        }

        case 'header-line':
          index = this.readHeaderLine(chunk, index, baseOffset, events);
          break;

        case 'header-await-lf': {
          if (chunk[index] !== LF) {
            this.raise(
              `Expected LF completing CRLF after marker ${markerHex(this.header?.marker ?? 0)}`,
              baseOffset + index,
              'missing-crlf',
              chunk[index] as number,
            );
          }
          const header = this.header;
          if (header === null) {
            throw new Error('Internal parser error: missing header context');
          }
          const line = this.concatHeader(header);
          this.header = null;
          this.dispatchHeader(header.marker, line, header.startOffset, events);
          index += 1;
          break;
        }

        case 'payload': {
          const payload = this.payload;
          if (payload === null) throw new Error('Internal parser error: missing payload');
          const take = Math.min(payload.length - payload.filled, chunkLength - index);
          if (take > 0) {
            payload.buffer.set(chunk.subarray(index, index + take), payload.filled);
            payload.filled += take;
          }
          index += take;
          if (payload.filled === payload.length) {
            this.state = 'payload-await-cr';
          }
          break;
        }

        case 'payload-await-cr': {
          if (chunk[index] !== CR) {
            this.raise(
              'Expected CR before trailing CRLF for fixed-length value',
              baseOffset + index,
              'invalid-crlf',
              chunk[index] as number,
            );
          }
          index += 1;
          this.state = 'payload-await-lf';
          break;
        }

        case 'payload-await-lf': {
          if (chunk[index] !== LF) {
            this.raise(
              'Expected LF after CR for trailing CRLF',
              baseOffset + index,
              'invalid-crlf',
              chunk[index] as number,
            );
          }
          index += 1;
          this.completeFixedPayload(events);
          break;
        }

        case 'stream-header':
          {
            const stream = this.stream;
            if (stream === null) throw new Error('Internal parser error: missing stream');
            if (chunk[index] !== SEMICOLON) {
              this.raise(
                'Streaming chunk header must start with ";"',
                baseOffset + index,
                'invalid-stream-chunk',
                chunk[index] as number,
              );
            }
            stream.headerParts = [chunk.subarray(index, index + 1)];
            stream.headerLength = 1;
            stream.headerStartOffset = baseOffset + index;
            index += 1;
            this.state = 'stream-header-line';
            break;
          }

        case 'stream-header-line':
          index = this.readStreamHeaderLine(chunk, index, baseOffset, events);
          break;

        case 'stream-header-await-lf': {
          if (chunk[index] !== LF) {
            this.raise(
              'Expected LF completing streaming chunk header CRLF',
              baseOffset + index,
              'invalid-stream-chunk',
              chunk[index] as number,
            );
          }
          const stream = this.stream;
          if (stream === null) throw new Error('Internal parser error: missing stream');
          const line = this.concatStreamHeader(stream);
          const headerEndOffset = baseOffset + index + 1;
          const headerStartOffset = stream.headerStartOffset;
          stream.headerParts = [];
          stream.headerLength = 0;
          this.parseStreamHeaderLine(line, headerStartOffset, headerEndOffset, events);
          index += 1;
          break;
        }

        case 'stream-chunk-payload': {
          const stream = this.stream;
          if (stream === null || stream.chunkBuffer === null) {
            throw new Error('Internal parser error: missing stream chunk');
          }
          const take = Math.min(stream.chunkLength - stream.chunkFilled, chunkLength - index);
          stream.chunkBuffer.set(chunk.subarray(index, index + take), stream.chunkFilled);
          stream.chunkFilled += take;
          index += take;
          if (stream.chunkFilled === stream.chunkLength) {
            this.state = 'stream-chunk-await-cr';
          }
          break;
        }

        case 'stream-chunk-await-cr': {
          if (chunk[index] !== CR) {
            this.raise(
              'Expected CR after streaming chunk data',
              baseOffset + index,
              'invalid-stream-chunk',
              chunk[index] as number,
            );
          }
          index += 1;
          this.state = 'stream-chunk-await-lf';
          break;
        }

        case 'stream-chunk-await-lf': {
          if (chunk[index] !== LF) {
            this.raise(
              'Expected LF after CR for streaming chunk terminator',
              baseOffset + index,
              'invalid-stream-chunk',
              chunk[index] as number,
            );
          }
          index += 1;
          this.completeStreamChunk(events);
          break;
        }
      }
    }

    this.byteOffset += chunkLength;
    return events;
  }

  end(): Resp3Event[] {
    if (this.failure !== null) throw this.failure;
    const incomplete =
      this.state !== 'value-marker' ||
      this.header !== null ||
      this.payload !== null ||
      this.stream !== null ||
      this.stack.length > 0 ||
      this.pendingAttributes !== null;
    if (incomplete) {
      const code: Resp3ErrorCode =
        this.state === 'value-marker' ||
        this.state === 'payload' ||
        this.state === 'stream-chunk-payload'
          ? 'unexpected-end'
          : 'missing-crlf';
      this.raise('Unexpected end of RESP3 stream before a complete message', this.byteOffset, code);
    }
    return [];
  }

  private raise(
    message: string,
    offset: number,
    code: Resp3ErrorCode,
    byte?: number,
  ): never {
    const error = new Resp3ParseError(message, { offset, code, byte });
    this.failure = error;
    throw error;
  }

  private isAggregateMarker(marker: number): boolean {
    return marker === 0x2a || marker === 0x25 || marker === 0x7e || marker === 0x3e || marker === 0x7c;
  }

  private appendHeaderPart(header: HeaderState, part: Uint8Array): void {
    if (part.length === 0) return;
    header.parts.push(part);
    header.length += part.length;
  }

  private concatHeader(header: HeaderState): Uint8Array {
    const line = new Uint8Array(header.length);
    let target = 0;
    for (const part of header.parts) {
      line.set(part, target);
      target += part.length;
    }
    return line;
  }

  private validateHeaderProgress(header: HeaderState): void {
    const line = this.concatHeader(header);
    const contentStart = header.startOffset + 1;
    if (header.marker === 0x24 && line.length === 1 && line[0] === 0x3f) {
      return;
    }
    if (header.marker === 0x24 || header.marker === 0x3d || this.isAggregateMarker(header.marker)) {
      this.validateLengthPrefixProgress(
        line,
        contentStart,
        header.marker === 0x24 || this.isAggregateMarker(header.marker),
      );
    }
  }

  private validateLengthPrefixProgress(
    line: Uint8Array,
    contentStart: number,
    allowMinusOne: boolean,
  ): void {
    if (line.length === 0) return;

    if (line[0] === 0x2d) {
      if (!allowMinusOne) {
        this.raise(
          'Length prefix must be unsigned decimal digits or exactly -1',
          contentStart,
          'invalid-length-prefix',
          line[0],
        );
      }
      if (line.length === 1) return;
      if (line[1] !== 0x31) {
        this.raise(
          'Negative length prefix must be exactly -1',
          contentStart + 1,
          'invalid-length-prefix',
          line[1],
        );
      }
      if (line.length === 2) return;
      this.raise(
        'Negative length prefix must be exactly -1',
        contentStart + 2,
        'invalid-length-prefix',
        line[2],
      );
    }

    let value = 0;
    for (let index = 0; index < line.length; index += 1) {
      const byte = line[index] as number;
      if (!isDigit(byte)) {
        this.raise('Length prefix contains a non-digit byte', contentStart + index, 'invalid-length-prefix', byte);
      }
      const digit = byte - 0x30;
      if (value > Math.floor((MAX_SAFE_LENGTH - digit) / 10)) {
        this.raise(
          'Length prefix exceeds JavaScript safe integer range',
          contentStart + index,
          'invalid-length-prefix',
          byte,
        );
      }
      value = value * 10 + digit;
    }
  }

  private readHeaderLine(
    chunk: Uint8Array,
    index: number,
    baseOffset: number,
    events: Resp3Event[],
  ): number {
    const header = this.header;
    if (header === null) throw new Error('Internal parser error: missing header context');

    const crIndex = chunk.indexOf(CR, index);
    if (crIndex === -1) {
      this.appendHeaderPart(header, chunk.subarray(index));
      this.validateHeaderProgress(header);
      return chunk.length;
    }
    if (crIndex === chunk.length - 1) {
      this.appendHeaderPart(header, chunk.subarray(index, crIndex));
      this.state = 'header-await-lf';
      this.validateHeaderProgress(header);
      return chunk.length;
    }
    if (chunk[crIndex + 1] !== LF) {
      this.raise(
        `Expected LF after CR in header for marker ${markerHex(header.marker)}`,
        baseOffset + crIndex + 1,
        'missing-crlf',
        chunk[crIndex + 1] as number,
      );
    }

    this.appendHeaderPart(header, chunk.subarray(index, crIndex));
    const line = this.concatHeader(header);
    this.header = null;
    this.dispatchHeader(header.marker, line, header.startOffset, events);
    return crIndex + 2;
  }

  private concatStreamHeader(stream: StreamState): Uint8Array {
    const line = new Uint8Array(stream.headerLength);
    let target = 0;
    for (const part of stream.headerParts) {
      line.set(part, target);
      target += part.length;
    }
    return line;
  }

  private validateStreamHeaderProgress(stream: StreamState): void {
    const line = this.concatStreamHeader(stream);
    if (line.length === 0 || line[0] !== SEMICOLON) {
      this.raise(
        'Streaming chunk header must start with ";"',
        stream.headerStartOffset,
        'invalid-stream-chunk',
        line[0],
      );
    }

    let value = 0;
    for (let index = 1; index < line.length; index += 1) {
      const byte = line[index] as number;
      if (!isDigit(byte)) {
        this.raise(
          'Streaming chunk length contains a non-digit byte',
          stream.headerStartOffset + index,
          'invalid-stream-chunk',
          byte,
        );
      }
      const digit = byte - 0x30;
      if (value > Math.floor((MAX_SAFE_LENGTH - digit) / 10)) {
        this.raise(
          'Streaming chunk length exceeds safe integer range',
          stream.headerStartOffset + index,
          'invalid-stream-chunk',
          byte,
        );
      }
      value = value * 10 + digit;
    }
  }

  private readStreamHeaderLine(
    chunk: Uint8Array,
    index: number,
    baseOffset: number,
    events: Resp3Event[],
  ): number {
    const stream = this.stream;
    if (stream === null) throw new Error('Internal parser error: missing stream');
    const crIndex = chunk.indexOf(CR, index);
    if (crIndex === -1) {
      const part = chunk.subarray(index);
      stream.headerParts.push(part);
      stream.headerLength += part.length;
      this.validateStreamHeaderProgress(stream);
      return chunk.length;
    }
    if (crIndex === chunk.length - 1) {
      const part = chunk.subarray(index, crIndex);
      stream.headerParts.push(part);
      stream.headerLength += part.length;
      this.state = 'stream-header-await-lf';
      this.validateStreamHeaderProgress(stream);
      return chunk.length;
    }
    if (chunk[crIndex + 1] !== LF) {
      this.raise(
        'Expected LF after CR in streaming chunk header',
        baseOffset + crIndex + 1,
        'invalid-stream-chunk',
        chunk[crIndex + 1] as number,
      );
    }

    const part = chunk.subarray(index, crIndex);
    stream.headerParts.push(part);
    stream.headerLength += part.length;
    const line = this.concatStreamHeader(stream);
    stream.headerParts = [];
    stream.headerLength = 0;
    const headerStartOffset = stream.headerStartOffset;
    const headerEndOffset = baseOffset + crIndex + 2;
    this.parseStreamHeaderLine(line, headerStartOffset, headerEndOffset, events);
    return crIndex + 2;
  }

  private dispatchHeader(
    marker: number,
    line: Uint8Array,
    startOffset: number,
    events: Resp3Event[],
  ): void {
    const contentStart = startOffset + 1;
    const headerEndOffset = startOffset + 1 + line.length + 2;
    const bareLfIndex = line.indexOf(LF);
    if (bareLfIndex !== -1) {
      this.raise(
        'Header line contains a bare LF before the required CRLF',
        contentStart + bareLfIndex,
        'missing-crlf',
        LF,
      );
    }

    switch (marker) {
      case 0x2b:
      case 0x2d: {
        const data = line.slice();
        const value: Resp3SimpleStringValue | Resp3ErrorValue =
          marker === 0x2b
            ? { type: 'simple-string', data, text: decodeUtf8(data) }
            : { type: 'error', data, text: decodeUtf8(data) };
        this.acceptValue(value, startOffset, headerEndOffset, events);
        this.state = 'value-marker';
        break;
      }

      case 0x5f: {
        if (line.length !== 0) {
          this.raise('Null marker must have an empty header line', contentStart, 'invalid-marker', line[0]);
        }
        this.acceptValue(
          { type: 'null', form: 'null-marker', marker },
          startOffset,
          headerEndOffset,
          events,
        );
        this.state = 'value-marker';
        break;
      }

      case 0x3a: {
        const value = this.parseIntegerLine(line, contentStart);
        this.acceptValue({ type: 'integer', value }, startOffset, headerEndOffset, events);
        this.state = 'value-marker';
        break;
      }

      case 0x2c: {
        const value = this.parseDoubleLine(line, contentStart);
        this.acceptValue(value, startOffset, headerEndOffset, events);
        this.state = 'value-marker';
        break;
      }

      case 0x23: {
        if (line.length !== 1 || (line[0] !== 0x74 && line[0] !== 0x66)) {
          this.raise('Boolean must be exactly "t" or "f"', contentStart, 'invalid-boolean', line[0]);
        }
        this.acceptValue(
          { type: 'boolean', value: line[0] === 0x74 },
          startOffset,
          headerEndOffset,
          events,
        );
        this.state = 'value-marker';
        break;
      }

      case 0x28: {
        const value = this.parseBigNumberLine(line, contentStart);
        this.acceptValue(value, startOffset, headerEndOffset, events);
        this.state = 'value-marker';
        break;
      }

      case 0x24: {
        if (line.length === 1 && line[0] === 0x3f) {
          this.beginStream(startOffset, headerEndOffset, events);
          this.state = 'stream-header';
          return;
        }
        const length = this.parseLengthLine(line, contentStart, true);
        if (length === -1) {
          this.acceptValue(
            { type: 'null', form: 'length-minus-one', marker },
            startOffset,
            headerEndOffset,
            events,
          );
          this.state = 'value-marker';
          return;
        }
        this.beginFixedPayload(marker, startOffset, headerEndOffset, length);
        this.state = 'payload';
        break;
      }

      case 0x3d: {
        const length = this.parseLengthLine(line, contentStart, false);
        this.beginFixedPayload(marker, startOffset, headerEndOffset, length);
        this.state = 'payload';
        break;
      }

      case 0x2a:
      case 0x25:
      case 0x7e:
      case 0x3e:
      case 0x7c:
        this.dispatchAggregateHeader(marker, line, startOffset, headerEndOffset, contentStart, events);
        break;

      default:
        this.raise(`Unsupported RESP3 type marker ${markerHex(marker)}`, startOffset, 'invalid-marker', marker);
    }
  }

  private parseIntegerLine(line: Uint8Array, contentStart: number): bigint {
    if (line.length === 0) {
      this.raise('Integer prefix is empty', contentStart, 'invalid-integer');
    }
    let digitStart = 0;
    if (line[0] === 0x2d) {
      digitStart = 1;
      if (line.length === 1) {
        this.raise('Integer has no digits after minus sign', contentStart + 1, 'invalid-integer', CR);
      }
    }
    for (let index = digitStart; index < line.length; index += 1) {
      const byte = line[index] as number;
      if (!isDigit(byte)) {
        this.raise('Integer contains a non-digit byte', contentStart + index, 'invalid-integer', byte);
      }
    }

    let value: bigint;
    try {
      value = BigInt(decodeAscii(line));
    } catch {
      this.raise('Integer is not a valid decimal number', contentStart, 'invalid-integer');
    }
    if (value < -0x8000000000000000n || value > 0x7fffffffffffffffn) {
      this.raise('Integer exceeds signed 64-bit RESP range', contentStart, 'invalid-integer');
    }
    return value;
  }

  private parseLengthLine(
    line: Uint8Array,
    contentStart: number,
    allowMinusOne: boolean,
  ): number {
    if (line.length === 0) {
      this.raise('Length prefix is empty', contentStart, 'invalid-length-prefix');
    }
    if (line[0] === 0x2d) {
      if (allowMinusOne && line.length === 2 && line[1] === 0x31) {
        return -1;
      }
      this.raise(
        'Length prefix must be unsigned decimal digits or exactly -1',
        contentStart,
        'invalid-length-prefix',
        line[0],
      );
    }

    let value = 0;
    for (let index = 0; index < line.length; index += 1) {
      const byte = line[index] as number;
      if (!isDigit(byte)) {
        this.raise('Length prefix contains a non-digit byte', contentStart + index, 'invalid-length-prefix', byte);
      }
      const digit = byte - 0x30;
      if (value > Math.floor((MAX_SAFE_LENGTH - digit) / 10)) {
        this.raise(
          'Length prefix exceeds JavaScript safe integer range',
          contentStart + index,
          'invalid-length-prefix',
          byte,
        );
      }
      value = value * 10 + digit;
    }
    return value;
  }

  private parseDoubleLine(line: Uint8Array, contentStart: number): Resp3DoubleValue {
    for (let index = 0; index < line.length; index += 1) {
      const byte = line[index] as number;
      const allowed =
        isDigit(byte) ||
        byte === 0x2d || // -
        byte === 0x2e || // .
        byte === 0x2b || // +
        byte === 0x65 || // e
        byte === 0x45 || // E
        byte === 0x69 || // i in inf
        byte === 0x6e || // n in inf/nan
        byte === 0x66 || // f in inf
        byte === 0x61; // a in nan
      if (!allowed) {
        this.raise('Invalid RESP3 double representation', contentStart + index, 'invalid-double', byte);
      }
    }

    const raw = decodeAscii(line);
    const special = raw === 'inf' || raw === '-inf' || raw === 'nan';
    const numericPattern = /^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$/;
    if (!special && !numericPattern.test(raw)) {
      this.raise('Invalid RESP3 double representation', contentStart, 'invalid-double', line[0]);
    }
    const value = Number(raw);
    if (!Number.isFinite(value) && !special) {
      this.raise('RESP3 double is out of numeric range', contentStart + line.length - 1, 'invalid-double');
    }
    return { type: 'double', value, raw };
  }

  private parseBigNumberLine(line: Uint8Array, contentStart: number): Resp3BigNumberValue {
    let digitStart = 0;
    if (line[0] === 0x2d) digitStart = 1;
    if (digitStart === line.length) {
      this.raise('BigNumber has no digits', contentStart + line.length, 'invalid-big-number');
    }
    for (let index = digitStart; index < line.length; index += 1) {
      const byte = line[index] as number;
      if (!isDigit(byte)) {
        this.raise('BigNumber contains a non-digit byte', contentStart + index, 'invalid-big-number', byte);
      }
    }

    const raw = decodeAscii(line);
    let value: bigint;
    try {
      value = BigInt(raw);
    } catch {
      this.raise('BigNumber is not a valid decimal integer', contentStart, 'invalid-big-number');
    }
    return { type: 'big-number', value, raw };
  }

  private dispatchAggregateHeader(
    marker: number,
    line: Uint8Array,
    startOffset: number,
    headerEndOffset: number,
    contentStart: number,
    events: Resp3Event[],
  ): void {
    const count = this.parseLengthLine(line, contentStart, true);
    if (count === -1) {
      this.acceptValue(
        { type: 'null', form: 'count-minus-one', marker },
        startOffset,
        headerEndOffset,
        events,
      );
      this.state = 'value-marker';
      return;
    }
    if (this.stack.length >= this.maxDepth) {
      this.raise(
        `RESP nesting depth exceeds maxDepth ${this.maxDepth}`,
        startOffset,
        'depth-exceeded',
        marker,
      );
    }

    const kind = this.aggregateKind(marker);
    const expectedValues = kind === 'map' || kind === 'attribute' ? count * 2 : count;
    const frame: ContainerFrame = {
      marker,
      startOffset,
      kind,
      expectedValues,
      remainingValues: expectedValues,
      values: [],
    };
    this.stack.push(frame);
    if (expectedValues === 0) {
      this.completeFrame(frame, headerEndOffset, events);
    }
    this.state = 'value-marker';
  }

  private aggregateKind(marker: number): ContainerFrame['kind'] {
    switch (marker) {
      case 0x2a:
        return 'array';
      case 0x25:
        return 'map';
      case 0x7e:
        return 'set';
      case 0x3e:
        return 'push';
      case 0x7c:
        return 'attribute';
      default:
        throw new Error(`Not an aggregate marker: ${marker}`);
    }
  }

  private beginFixedPayload(
    marker: number,
    startOffset: number,
    headerEndOffset: number,
    length: number,
  ): void {
    try {
      this.payload = {
        marker,
        startOffset,
        headerEndOffset,
        length,
        filled: 0,
        buffer: new Uint8Array(length),
      };
    } catch {
      this.raise(
        `Declared payload length ${length} cannot be allocated`,
        startOffset + 1,
        'invalid-length-prefix',
      );
    }
  }

  private completeFixedPayload(events: Resp3Event[]): void {
    const payload = this.payload;
    if (payload === null) throw new Error('Internal parser error: missing payload');
    const data = payload.buffer;
    this.payload = null;
    const endOffset = payload.headerEndOffset + payload.length + 2;

    if (payload.marker === 0x24) {
      this.acceptValue(
        { type: 'bulk-string', data, text: decodeUtf8(data) },
        payload.startOffset,
        endOffset,
        events,
      );
    } else if (payload.marker === 0x3d) {
      const colon = data.indexOf(0x3a);
      if (colon <= 0) {
        this.raise(
          'Verbatim string must contain a non-empty encoding before ":"',
          payload.headerEndOffset + (colon === -1 ? payload.length : colon),
          'invalid-verbatim-string',
          colon >= 0 ? (data[colon] as number) : undefined,
        );
      }
      const encoding = decodeAscii(data.subarray(0, colon));
      this.acceptValue(
        {
          type: 'verbatim-string',
          encoding,
          content: data,
          data: data.subarray(colon + 1),
          text: decodeUtf8(data.subarray(colon + 1)),
        },
        payload.startOffset,
        endOffset,
        events,
      );
    } else {
      throw new Error(`Internal parser error: payload marker ${payload.marker}`);
    }
    this.state = 'value-marker';
  }

  private beginStream(startOffset: number, headerEndOffset: number, events: Resp3Event[]): void {
    const stream: StreamState = {
      id: this.nextStreamId,
      startOffset,
      chunkIndex: 0,
      totalBytes: 0,
      headerParts: [],
      headerLength: 0,
      headerStartOffset: headerEndOffset,
      chunkHeaderStartOffset: headerEndOffset,
      chunkDataOffset: headerEndOffset + 2,
      chunkLength: 0,
      chunkFilled: 0,
      chunkBuffer: null,
    };
    this.nextStreamId += 1;
    this.stream = stream;
    events.push({
      type: 'stream-start',
      streamId: stream.id,
      startOffset,
      endOffset: headerEndOffset,
    });
  }

  private parseStreamHeaderLine(
    line: Uint8Array,
    headerStartOffset: number,
    headerEndOffset: number,
    events: Resp3Event[],
  ): void {
    const stream = this.stream;
    if (stream === null) throw new Error('Internal parser error: missing stream');
    if (line.length < 2 || line[0] !== SEMICOLON) {
      this.raise(
        'Streaming chunk header must be "; <length>"',
        headerStartOffset,
        'invalid-stream-chunk',
        line[0],
      );
    }

    const digits = line.subarray(1);
    let length = 0;
    for (let index = 0; index < digits.length; index += 1) {
      const byte = digits[index] as number;
      if (!isDigit(byte)) {
        this.raise(
          'Streaming chunk length contains a non-digit byte',
          headerStartOffset + 1 + index,
          'invalid-stream-chunk',
          byte,
        );
      }
      const digit = byte - 0x30;
      if (length > Math.floor((MAX_SAFE_LENGTH - digit) / 10)) {
        this.raise(
          'Streaming chunk length exceeds safe integer range',
          headerStartOffset + 1 + index,
          'invalid-stream-chunk',
          byte,
        );
      }
      length = length * 10 + digit;
    }

    if (length === 0) {
      events.push({
        type: 'stream-end',
        streamId: stream.id,
        startOffset: headerStartOffset,
        endOffset: headerEndOffset,
        chunkCount: stream.chunkIndex,
        byteLength: stream.totalBytes,
      });
      const streamStartOffset = stream.startOffset;
      const value: Resp3StreamingStringValue = {
        type: 'streaming-string',
        chunkCount: stream.chunkIndex,
        byteLength: stream.totalBytes,
      };
      this.stream = null;
      this.acceptValue(value, streamStartOffset, headerEndOffset, events);
      this.state = 'value-marker';
      return;
    }

    stream.chunkLength = length;
    stream.chunkFilled = 0;
    try {
      stream.chunkBuffer = new Uint8Array(length);
    } catch {
      this.raise(
        `Declared streaming chunk length ${length} cannot be allocated`,
        headerStartOffset + 1,
        'invalid-stream-chunk',
      );
    }
    stream.chunkHeaderStartOffset = headerStartOffset;
    stream.chunkDataOffset = headerEndOffset;
    this.state = 'stream-chunk-payload';
  }

  private completeStreamChunk(events: Resp3Event[]): void {
    const stream = this.stream;
    if (stream === null || stream.chunkBuffer === null) {
      throw new Error('Internal parser error: missing stream chunk');
    }
    const data = stream.chunkBuffer;
    const endOffset = stream.chunkDataOffset + stream.chunkLength + 2;
    events.push({
      type: 'stream-chunk',
      streamId: stream.id,
      index: stream.chunkIndex,
      data,
      startOffset: stream.chunkHeaderStartOffset,
      dataOffset: stream.chunkDataOffset,
      endOffset,
    });
    stream.chunkIndex += 1;
    stream.totalBytes += stream.chunkLength;
    stream.chunkBuffer = null;
    stream.chunkLength = 0;
    stream.chunkFilled = 0;
    this.state = 'stream-header';
  }

  private acceptValue(
    value: Resp3Value,
    startOffset: number,
    endOffset: number,
    events: Resp3Event[],
  ): void {
    if (this.stack.length === 0) {
      if (value.type === 'attribute' && this.pendingAttributes === null) {
        this.pendingAttributes = value;
        this.pendingAttributeRange = { startOffset, endOffset };
        return;
      }

      const attributes = this.pendingAttributes;
      const attributeRange = this.pendingAttributeRange;
      this.pendingAttributes = null;
      this.pendingAttributeRange = null;
      const message: Resp3DecodedMessage = attributes === null ? { root: value } : { root: value, attributes };
      events.push({
        type: 'message',
        message,
        startOffset,
        endOffset,
        ...(attributeRange === null
          ? {}
          : {
              attributeStartOffset: attributeRange.startOffset,
              attributeEndOffset: attributeRange.endOffset,
            }),
      });
      return;
    }

    const frame = this.stack[this.stack.length - 1] as ContainerFrame;
    frame.values.push(value);
    frame.remainingValues -= 1;
    if (frame.remainingValues === 0) {
      this.completeFrame(frame, endOffset, events);
    }
  }

  private completeFrame(frame: ContainerFrame, endOffset: number, events: Resp3Event[]): void {
    const top = this.stack[this.stack.length - 1];
    if (top !== frame) {
      throw new Error('Internal parser error: completed frame is not at stack top');
    }
    this.stack.pop();
    this.acceptValue(this.buildContainerValue(frame), frame.startOffset, endOffset, events);
  }

  private buildContainerValue(frame: ContainerFrame): Resp3Value {
    switch (frame.kind) {
      case 'array':
        return { type: 'array', values: frame.values };
      case 'set':
        return { type: 'set', values: frame.values };
      case 'push':
        return { type: 'push', values: frame.values };
      case 'map':
        return { type: 'map', entries: this.toEntries(frame.values) };
      case 'attribute':
        return { type: 'attribute', entries: this.toEntries(frame.values) };
    }
  }

  private toEntries(values: readonly Resp3Value[]): readonly (readonly [Resp3Value, Resp3Value])[] {
    if (values.length % 2 !== 0) {
      throw new Error('Internal parser error: map or attribute has an odd value count');
    }
    const entries: (readonly [Resp3Value, Resp3Value])[] = [];
    for (let index = 0; index < values.length; index += 2) {
      entries.push([values[index] as Resp3Value, values[index + 1] as Resp3Value]);
    }
    return entries;
  }
}

export default Resp3StreamParser;
