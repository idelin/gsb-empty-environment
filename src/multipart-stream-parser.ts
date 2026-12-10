import {
  BoundaryLineReader,
  inspectBoundaryLine,
  type BoundaryLineFeedResult,
} from './boundary-line-reader.ts';
import {
  findAnchorCandidate,
  matchDashBoundaryAt,
  createDashBoundaryPattern,
  createLineAnchorPattern,
  createCarriageAnchorPattern,
  type BoundaryCandidate,
} from './boundary-scanner.ts';
import {
  buildKmpPrefix,
  concatBytes,
  decodeLatin1,
  toUint8Array,
} from './byte-utils.ts';
import {
  findHeaderSeparator,
  parseHeaderBlock,
} from './header-parser.ts';
import { MultipartParseError } from './multipart-errors.ts';
import type {
  MultipartEvent,
  MultipartStreamParserOptions,
} from './multipart-types.ts';

const EMPTY_BYTES = new Uint8Array(0);
const HEADER_TAIL_LIMIT = 4;

type ParserState =
  | 'preamble'
  | 'delimiter'
  | 'headers'
  | 'body'
  | 'epilogue';

type DelimiterOrigin = 'preamble' | 'body';

export class MultipartStreamParser {
  private readonly boundaryBytes: Uint8Array;
  private readonly boundaryText: string;
  private readonly dashPattern: Uint8Array;
  private readonly anchorPattern: Uint8Array;
  private readonly anchorPrefix: Uint32Array;
  private readonly carriageAnchorPattern: Uint8Array;
  private readonly carriageAnchorPrefix: Uint32Array;
  private readonly offsetBase: number;
  private readonly maxHeaderBytes: number;
  private readonly eventHandler?: (event: MultipartEvent) => void;

  private readonly eventQueue: MultipartEvent[] = [];
  private state: ParserState = 'preamble';
  private carry: Uint8Array = EMPTY_BYTES;
  private carryBase = 0;
  private totalBytes = 0;
  private ended = false;
  private directBoundaryResolved = false;

  private currentPartIndex = 0;
  private delimiterReader: BoundaryLineReader | null = null;
  private delimiterOrigin: DelimiterOrigin = 'preamble';
  private delimiterTrace: Uint8Array[] = [];

  private headerChunks: Uint8Array[] = [];
  private headerLength = 0;
  private headerStartOffset = 0;

  private closed = false;

  constructor(options: MultipartStreamParserOptions) {
    if (typeof options.boundary === 'string') {
      this.boundaryBytes = new TextEncoder().encode(options.boundary);
    } else {
      this.boundaryBytes = options.boundary.slice();
    }

    if (this.boundaryBytes.length === 0) {
      throw new TypeError('multipart boundary must not be empty');
    }
    for (const byte of this.boundaryBytes) {
      if (byte === 0x0d || byte === 0x0a || byte === 0x00) {
        throw new TypeError('multipart boundary must not contain CR, LF, or NUL');
      }
    }

    this.boundaryText = decodeLatin1(this.boundaryBytes);
    this.dashPattern = createDashBoundaryPattern(this.boundaryBytes);
    this.anchorPattern = createLineAnchorPattern(this.dashPattern);
    this.anchorPrefix = buildKmpPrefix(this.anchorPattern);
    this.carriageAnchorPattern = createCarriageAnchorPattern(this.dashPattern);
    this.carriageAnchorPrefix = buildKmpPrefix(this.carriageAnchorPattern);
    this.offsetBase = options.offsetBase ?? 0;
    this.maxHeaderBytes = options.maxHeaderBytes ?? Number.MAX_SAFE_INTEGER;
    this.eventHandler = options.onEvent;
  }

  get boundary(): string {
    return this.boundaryText;
  }

  get isClosed(): boolean {
    return this.closed;
  }

  get isEnded(): boolean {
    return this.ended;
  }

  get receivedBytes(): number {
    return this.totalBytes;
  }

  get bufferedBytes(): number {
    return this.carry.length + this.headerLength;
  }

  get lookaheadBytes(): number {
    return this.carry.length;
  }

  push(chunk: Uint8Array | ArrayBuffer | ArrayBufferView): MultipartEvent[] {
    if (this.ended) {
      throw new MultipartParseError(
        'PARSER_FINISHED',
        'cannot push chunks after parser end',
        this.offsetBase + this.totalBytes,
      );
    }

    const bytes = toUint8Array(chunk);
    const chunkStart = this.totalBytes;
    this.totalBytes += bytes.length;
    this.eventQueue.length = 0;

    const input =
      this.carry.length > 0 ? concatBytes([this.carry, bytes]) : bytes;
    const inputBase =
      this.carry.length > 0 ? this.carryBase : this.offsetBase + chunkStart;

    const consumedPosition = this.run(input, inputBase, false);
    this.carry = input.slice(consumedPosition);
    this.carryBase = inputBase + consumedPosition;

    return this.drainEvents();
  }

  end(): MultipartEvent[] {
    if (this.ended) return [];

    this.eventQueue.length = 0;
    const input = this.carry;
    const inputBase = this.carryBase;
    this.carry = EMPTY_BYTES;

    this.run(input, inputBase, true);
    this.ended = true;
    this.emit({
      kind: 'end',
      offset: this.offsetBase + this.totalBytes,
    });

    return this.drainEvents();
  }

  private drainEvents(): MultipartEvent[] {
    const events = this.eventQueue.slice();
    this.eventQueue.length = 0;
    return events;
  }

  private emit(event: MultipartEvent): void {
    this.eventQueue.push(event);
    this.eventHandler?.(event);
  }

  private run(input: Uint8Array, baseOffset: number, final: boolean): number {
    let position = 0;

    while (true) {
      const previousState = this.state;

      switch (this.state) {
        case 'preamble':
          position = this.handlePreamble(input, position, baseOffset, final);
          break;
        case 'delimiter':
          position = this.handleDelimiter(input, position, baseOffset, final);
          break;
        case 'headers':
          position = this.handleHeaders(input, position, baseOffset, final);
          break;
        case 'body':
          position = this.handleBody(input, position, baseOffset, final);
          break;
        case 'epilogue':
          position = this.handleEpilogue(input, position, baseOffset);
          break;
      }

      if (this.state !== previousState) continue;
      break;
    }

    return position;
  }

  private handlePreamble(
    input: Uint8Array,
    position: number,
    baseOffset: number,
    final: boolean,
  ): number {
    const candidate = this.findBoundaryCandidate(
      input,
      position,
      baseOffset,
      'preamble',
    );

    if (candidate !== null) {
      if (candidate.lineStart > position) {
        this.emit({
          kind: 'preamble',
          offset: baseOffset + position,
          data: input.subarray(position, candidate.lineStart),
        });
      }
      this.beginDelimiter(candidate, baseOffset, 'preamble');
      return candidate.lineStart;
    }

    if (final) {
      throw new MultipartParseError(
        'BOUNDARY_NOT_FOUND',
        `missing first multipart boundary ${JSON.stringify(this.boundaryText)}`,
        this.offsetBase + this.totalBytes,
      );
    }

    const retainLength = this.anchorPattern.length;
    const consumeEnd = Math.max(position, input.length - retainLength);
    if (consumeEnd > position) {
      this.emit({
        kind: 'preamble',
        offset: baseOffset + position,
        data: input.subarray(position, consumeEnd),
      });
    }
    return consumeEnd;
  }

  private handleBody(
    input: Uint8Array,
    position: number,
    baseOffset: number,
    final: boolean,
  ): number {
    const candidate = this.findBoundaryCandidate(
      input,
      position,
      baseOffset,
      'body',
    );

    if (candidate !== null) {
      if (candidate.lineStart > position) {
        this.emit({
          kind: 'data',
          partIndex: this.currentPartIndex,
          offset: baseOffset + position,
          data: input.subarray(position, candidate.lineStart),
        });
      }
      this.beginDelimiter(candidate, baseOffset, 'body');
      return candidate.lineStart;
    }

    if (final) {
      throw new MultipartParseError(
        'BOUNDARY_NOT_FOUND',
        `missing closing multipart boundary ${JSON.stringify(this.boundaryText)}`,
        this.offsetBase + this.totalBytes,
      );
    }

    const retainLength = this.anchorPattern.length;
    const consumeEnd = Math.max(position, input.length - retainLength);
    if (consumeEnd > position) {
      this.emit({
        kind: 'data',
        partIndex: this.currentPartIndex,
        offset: baseOffset + position,
        data: input.subarray(position, consumeEnd),
      });
    }
    return consumeEnd;
  }

  private findBoundaryCandidate(
    input: Uint8Array,
    position: number,
    baseOffset: number,
    origin: DelimiterOrigin,
  ): BoundaryCandidate | null {
    let searchFrom = position;

    if (
      origin === 'preamble' &&
      !this.directBoundaryResolved &&
      baseOffset === this.offsetBase &&
      position === 0 &&
      input.length >= this.dashPattern.length
    ) {
      const direct = matchDashBoundaryAt(
        input,
        position,
        this.dashPattern,
      );
      if (direct !== null) {
        this.directBoundaryResolved = true;
        const inspection = inspectBoundaryLine(
          input,
          direct.lineStart,
          this.boundaryBytes,
          direct.startsAtDash,
        );
        if (inspection.status === 'valid' || inspection.status === 'incomplete') {
          return direct;
        }
        searchFrom = direct.markerEnd + 1;
      } else {
        this.directBoundaryResolved = true;
      }
    }

    while (true) {
      const lineFeedCandidate = findAnchorCandidate(
        input,
        searchFrom,
        this.anchorPattern,
        this.anchorPrefix,
      );
      const carriageReturnCandidate = findAnchorCandidate(
        input,
        searchFrom,
        this.carriageAnchorPattern,
        this.carriageAnchorPrefix,
      );

      let candidate: BoundaryCandidate | null;
      if (lineFeedCandidate !== null && carriageReturnCandidate !== null) {
        candidate =
          lineFeedCandidate.lineStart <= carriageReturnCandidate.lineStart
            ? lineFeedCandidate
            : carriageReturnCandidate;
      } else {
        candidate = lineFeedCandidate ?? carriageReturnCandidate;
      }
      if (candidate === null) return null;

      const inspection = inspectBoundaryLine(
        input,
        candidate.lineStart,
        this.boundaryBytes,
        candidate.startsAtDash,
      );
      if (inspection.status === 'valid' || inspection.status === 'incomplete') {
        return candidate;
      }

      searchFrom = candidate.markerEnd + 1;
    }
  }

  private beginDelimiter(
    candidate: BoundaryCandidate,
    baseOffset: number,
    origin: DelimiterOrigin,
  ): void {
    this.delimiterOrigin = origin;
    this.delimiterTrace = [];
    this.delimiterReader = new BoundaryLineReader(
      this.boundaryBytes,
      baseOffset + candidate.lineStart,
      candidate.startsAtDash,
    );
    this.state = 'delimiter';
  }

  private handleDelimiter(
    input: Uint8Array,
    position: number,
    baseOffset: number,
    final: boolean,
  ): number {
    const reader = this.delimiterReader;
    if (reader === null) {
      throw new MultipartParseError(
        'INVALID_BOUNDARY_LINE',
        'delimiter state has no boundary reader',
        baseOffset + position,
      );
    }

    let result: BoundaryLineFeedResult;
    try {
      result = reader.feed(input, position, baseOffset);
    } catch (error) {
      if (
        error instanceof MultipartParseError &&
        error.code === 'INVALID_BOUNDARY_LINE'
      ) {
        return this.recoverRejectedCandidate(reader, position);
      }
      throw error;
    }

    if (!reader.complete && final) {
      reader.finish(baseOffset + input.length);
    }

    if (reader.complete) {
      return this.completeBoundaryLine(reader, result.nextPos, baseOffset);
    }

    if (!final && result.nextPos > position) {
      this.delimiterTrace.push(input.slice(position, result.nextPos));
    }
    return result.nextPos;
  }

  private recoverRejectedCandidate(
    reader: BoundaryLineReader,
    position: number,
  ): number {
    const trace = concatBytes(this.delimiterTrace);
    if (trace.length > 0) {
      if (this.delimiterOrigin === 'preamble') {
        this.emit({
          kind: 'preamble',
          offset: reader.startOffset,
          data: trace,
        });
      } else {
        this.emit({
          kind: 'data',
          partIndex: this.currentPartIndex,
          offset: reader.startOffset,
          data: trace,
        });
      }
    }

    this.delimiterReader = null;
    this.delimiterTrace = [];
    this.state = this.delimiterOrigin;
    return position;
  }

  private completeBoundaryLine(
    reader: BoundaryLineReader,
    nextPosition: number,
    baseOffset: number,
  ): number {
    const lineEndOffset = reader.lineEndOffset ?? baseOffset + nextPosition;
    const boundaryOffset = reader.startOffset;

    this.emit({
      kind: 'boundary',
      partIndex:
        this.delimiterOrigin === 'body' ? this.currentPartIndex : 0,
      offset: boundaryOffset,
      lineEndOffset,
      boundary: this.boundaryText,
      closing: reader.close,
    });

    if (this.delimiterOrigin === 'preamble') {
      if (reader.close) {
        this.closed = true;
        this.state = 'epilogue';
      } else {
        this.currentPartIndex = 0;
        this.startHeaders(lineEndOffset);
      }
    } else {
      const partIndex = this.currentPartIndex;
      this.emit({
        kind: 'partEnd',
        partIndex,
        offset: boundaryOffset,
        boundaryOffset,
        closing: reader.close,
      });

      if (reader.close) {
        this.closed = true;
        this.state = 'epilogue';
      } else {
        this.currentPartIndex = partIndex + 1;
        this.startHeaders(lineEndOffset);
      }
    }

    this.delimiterReader = null;
    return nextPosition;
  }

  private startHeaders(headerStartOffset: number): void {
    this.headerChunks = [];
    this.headerLength = 0;
    this.headerStartOffset = headerStartOffset;
    this.state = 'headers';
  }

  private handleHeaders(
    input: Uint8Array,
    position: number,
    baseOffset: number,
    final: boolean,
  ): number {
    const atHeaderStart = baseOffset + position === this.headerStartOffset;
    const separator = findHeaderSeparator(input, position, {
      allowLeadingEmpty: atHeaderStart,
    });
    if (separator !== null) {
      const headerEnd = separator.end;
      const piece = input.subarray(position, headerEnd);
      this.headerChunks.push(piece);
      this.headerLength += piece.length;
      this.enforceHeaderLimit(this.headerLength, this.headerStartOffset);

      const rawHeaders = concatBytes(this.headerChunks);
      this.enforceHeaderLimit(rawHeaders.length, this.headerStartOffset);
      const headers = parseHeaderBlock(rawHeaders, this.headerStartOffset);

      this.emit({
        kind: 'headers',
        partIndex: this.currentPartIndex,
        offset: this.headerStartOffset,
        bodyOffset: baseOffset + headerEnd,
        headers,
        rawHeaders,
      });

      this.headerChunks = [];
      this.headerLength = 0;
      this.state = 'body';
      return headerEnd;
    }

    if (final) {
      throw new MultipartParseError(
        'HEADER_BLOCK_INCOMPLETE',
        'missing blank line terminating part headers',
        this.offsetBase + this.totalBytes,
      );
    }

    const consumeEnd = Math.max(position, input.length - HEADER_TAIL_LIMIT);
    if (consumeEnd > position) {
      const piece = input.slice(position, consumeEnd);
      this.headerChunks.push(piece);
      this.headerLength += piece.length;
      this.enforceHeaderLimit(
        this.headerLength,
        this.headerStartOffset + this.headerLength,
      );
    }
    return consumeEnd;
  }

  private enforceHeaderLimit(length: number, offset: number): void {
    if (length > this.maxHeaderBytes) {
      throw new MultipartParseError(
        'HEADER_TOO_LARGE',
        `header block exceeds ${this.maxHeaderBytes} bytes`,
        offset,
      );
    }
  }

  private handleEpilogue(
    input: Uint8Array,
    position: number,
    baseOffset: number,
  ): number {
    if (input.length > position) {
      this.emit({
        kind: 'epilogue',
        offset: baseOffset + position,
        data: input.subarray(position),
      });
    }
    return input.length;
  }
}
