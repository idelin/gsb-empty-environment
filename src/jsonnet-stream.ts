export type JsonnetErrorCode =
  | 'unexpected-character'
  | 'unexpected-token'
  | 'invalid-escape'
  | 'invalid-unicode-escape'
  | 'invalid-surrogate'
  | 'unterminated-string'
  | 'unterminated-comment'
  | 'invalid-text-block-header'
  | 'text-block-indentation'
  | 'text-block-closing'
  | 'text-block-unclosed'
  | 'invalid-visibility'
  | 'bracket-mismatch'
  | 'unclosed-bracket'
  | 'invalid-number'
  | 'already-finished'
  | 'internal';

export interface SourcePosition {
  offset: number;
  line: number;
  column: number;
  byteColumn: number;
}

export type Visibility = 'default' | 'hidden' | 'forced';
export type LiteralForm = 'escaped' | 'verbatim';
export type ExpressionKind = 'object' | 'array' | 'parenthesized' | 'parameters';

export type JsonnetEvent =
  | { type: 'document:start'; loc: SourcePosition }
  | { type: 'document:end'; loc: SourcePosition }
  | {
      type: 'comment';
      style: 'line' | 'block';
      marker: '//' | '#' | '/*';
      text: string;
      start: SourcePosition;
      end: SourcePosition;
    }
  | {
      type: 'token';
      tokenType: 'identifier' | 'keyword' | 'number' | 'operator' | 'punctuation';
      text: string;
      start: SourcePosition;
      end: SourcePosition;
    }
  | {
      type: 'string:start';
      id: number;
      form: LiteralForm;
      quote: '"' | "'";
      start: SourcePosition;
    }
  | { type: 'string:data'; id: number; sequence: number; data: string }
  | {
      type: 'string:end';
      id: number;
      form: LiteralForm;
      quote: '"' | "'";
      value?: string;
      start: SourcePosition;
      end: SourcePosition;
    }
  | {
      type: 'text-block:start';
      id: number;
      marker: '|||' | '|||-';
      stripFinalNewline: boolean;
      start: SourcePosition;
      headerEnd: SourcePosition;
    }
  | { type: 'text-block:indent'; id: number; indent: string; byteLength: number; loc: SourcePosition }
  | {
      type: 'text-block:line';
      id: number;
      index: number;
      text: string;
      lineEnding: '\n' | '\r\n' | null;
      final: boolean;
      start: SourcePosition;
      end: SourcePosition;
    }
  | { type: 'text-block:end'; id: number; value?: string; start: SourcePosition; end: SourcePosition }
  | {
      type: 'expression:start';
      id: number;
      kind: ExpressionKind;
      role: 'object' | 'array' | 'group' | 'call' | 'function-params' | 'field-params' | 'computed-key';
      depth: number;
      start: SourcePosition;
    }
  | {
      type: 'expression:end';
      id: number;
      kind: ExpressionKind;
      role: ExpressionRole;
      depth: number;
      start: SourcePosition;
      end: SourcePosition;
    }
  | {
      type: 'object:field';
      phase: 'start' | 'end';
      id: number;
      objectId: number;
      name: string | null;
      nameComputed: boolean;
      visibility?: Visibility;
      merge?: boolean;
      operator?: string;
      start: SourcePosition;
      end?: SourcePosition;
      operatorStart?: SourcePosition;
      operatorEnd?: SourcePosition;
    }
  | {
      type: 'declaration';
      phase: 'start' | 'end';
      id: number;
      scope: 'root' | 'object' | 'expression';
      kind: 'local';
      start: SourcePosition;
      end?: SourcePosition;
    }
  | {
      type: 'binding';
      phase: 'start' | 'end';
      id: number;
      declarationId: number;
      name: string;
      start: SourcePosition;
      end: SourcePosition;
    }
  | { type: 'function'; phase: 'start'; id: number; start: SourcePosition }
  | { type: 'assert'; phase: 'start'; id: number; start: SourcePosition }
  | {
      type: 'conditional';
      phase: 'start' | 'branch' | 'end';
      id: number;
      branch?: 'condition' | 'then' | 'else';
      start: SourcePosition;
      end?: SourcePosition;
    }
  | {
      type: 'comprehension';
      phase: 'start' | 'clause' | 'binding' | 'in' | 'filter' | 'end';
      id: number;
      container?: 'array' | 'object';
      clause?: number;
      name?: string;
      start: SourcePosition;
      end?: SourcePosition;
    };

export type ExpressionRole = 'object' | 'array' | 'group' | 'call' | 'function-params' | 'field-params' | 'computed-key';

export interface JsonnetStreamParserOptions {
  onEvent?: (event: JsonnetEvent) => void;
  emitTokens?: boolean;
  literalValueLimit?: number;
}

export class JsonnetStreamError extends Error {
  readonly code: JsonnetErrorCode;
  readonly offset: number;
  readonly line: number;
  readonly column: number;
  readonly byteColumn: number;
  readonly startOffset?: number;
  readonly relatedOffset?: number;

  constructor(
    code: JsonnetErrorCode,
    message: string,
    loc: SourcePosition,
    details: { startOffset?: number; relatedOffset?: number; cause?: unknown } = {},
  ) {
    super(message, { cause: details.cause } as ErrorOptions);
    this.name = 'JsonnetStreamError';
    this.code = code;
    this.offset = loc.offset;
    this.line = loc.line;
    this.column = loc.column;
    this.byteColumn = loc.byteColumn;
    if (details.startOffset !== undefined) this.startOffset = details.startOffset;
    if (details.relatedOffset !== undefined) this.relatedOffset = details.relatedOffset;
  }
}

type Chunk = Uint8Array | ArrayBuffer | ArrayBufferView;
type Mode =
  | 'code'
  | 'identifier'
  | 'number'
  | 'operator'
  | 'colonRun'
  | 'pipeRun'
  | 'slashPending'
  | 'atSign'
  | 'lineComment'
  | 'blockComment'
  | 'escapedString'
  | 'verbatimString'
  | 'textHeader'
  | 'textBody'
  | 'done';

interface Frame {
  id: number;
  kind: 'object' | 'array' | 'paren';
  role: ExpressionRole;
  start: SourcePosition;
  object?: ObjectFrameState;
  comprehension?: ComprehensionState;
}

interface ObjectMember {
  kind: 'field' | 'local' | 'assert';
  phase: 'name' | 'after-name' | 'after-params' | 'operator-plus' | 'value' | 'computed-name';
  name?: string | null;
  nameStart?: SourcePosition;
  nameEnd?: SourcePosition;
  fieldId?: number;
  declarationId?: number;
  bindingId?: number;
  merge?: boolean;
  visibility?: Visibility;
  operator?: string;
  operatorStart?: SourcePosition;
  operatorEnd?: SourcePosition;
  params?: boolean;
}

interface ObjectFrameState {
  member: ObjectMember | null;
}

interface ComprehensionState {
  id: number;
  start: SourcePosition;
  container: 'array' | 'object';
  clauseCount: number;
  variablePending: boolean;
  phase: 'binding' | 'iterable' | 'filter';
}

interface ConditionalState {
  id: number;
  start: SourcePosition;
  depth: number;
  branch: 'condition' | 'then' | 'else';
}

interface LocalContext {
  id: number;
  depth: number;
  phase: 'name' | 'after-name' | 'after-params' | 'operator' | 'value';
  name?: string;
  nameStart?: SourcePosition;
  nameEnd?: SourcePosition;
  bindingId: number;
}

interface CommentState {
  style: 'line' | 'block';
  marker: '//' | '#' | '/*';
  start: SourcePosition;
  parts: Uint8Array[];
  length: number;
  blockStar: boolean;
}

interface CanonicalSink {
  append(text: string): void;
  finish(): string | undefined;
}

interface LiteralState {
  id: number;
  form: LiteralForm;
  quote: number;
  start: SourcePosition;
  mode: 'raw' | 'escape' | 'unicode';
  escapeStart?: SourcePosition;
  unicodeStart?: SourcePosition;
  unicodeRemaining: number;
  unicodeValue: number;
  highSurrogate: number | null;
  expectLowSurrogate: boolean;
  highSurrogateStart?: SourcePosition;
  quotePending?: { start: SourcePosition; end: SourcePosition };
  decoder: TextDecoder;
  sink: CanonicalSink;
}

interface TextLineRecord {
  index: number;
  text: string;
  eol: '\n' | '\r\n';
  start: SourcePosition;
  end: SourcePosition;
}

interface TextBlockState {
  id: number;
  start: SourcePosition;
  markerEnd: SourcePosition;
  stripFinalNewline: boolean;
  dashSeen: boolean;
  indent: number[] | null;
  lineBytes: number[];
  lineStart: SourcePosition;
  lineEnd: SourcePosition | null;
  lineHasNonWhitespace: boolean;
  leadingWhitespace: number[];
  linePhase: 'leading' | 'content' | 'closing';
  beginsIndent: boolean;
  closePipes: number;
  closeStart?: SourcePosition;
  lineCount: number;
  pendingLine: TextLineRecord | null;
  valueParts: string[];
  valueLength: number;
  collectingValue: boolean;
  decoder: TextDecoder;
}

const KEYWORDS = new Set([
  'assert',
  'else',
  'error',
  'false',
  'for',
  'function',
  'if',
  'import',
  'importbin',
  'importstr',
  'in',
  'local',
  'null',
  'self',
  'super',
  'tailstrict',
  'then',
  'true',
  'typeof',
]);

const SIMPLE_ESCAPES: Record<number, string> = {
  34: '"',
  39: "'",
  92: '\\',
  47: '/',
  98: '\b',
  102: '\f',
  110: '\n',
  114: '\r',
  116: '\t',
};

const OPERATOR_BYTES = new Set([43, 45, 42, 47, 37, 61, 60, 62, 33, 38, 124, 94, 126, 63]);

function isWhitespaceByte(byte: number): boolean {
  return byte === 32 || byte === 9 || byte === 10 || byte === 13;
}

function isIdentifierStart(byte: number): boolean {
  return byte === 95 || (byte >= 65 && byte <= 90) || (byte >= 97 && byte <= 122) || byte >= 128;
}

function isIdentifierPart(byte: number): boolean {
  return isIdentifierStart(byte) || (byte >= 48 && byte <= 57);
}

function hexDigitValue(byte: number): number {
  if (byte >= 48 && byte <= 57) return byte - 48;
  if (byte >= 65 && byte <= 70) return byte - 65 + 10;
  if (byte >= 97 && byte <= 102) return byte - 97 + 10;
  return -1;
}

function isHighSurrogateCodeUnit(value: number): boolean {
  return value >= 0xd800 && value <= 0xdbff;
}

function isLowSurrogateCodeUnit(value: number): boolean {
  return value >= 0xdc00 && value <= 0xdfff;
}

function bytesToUint8(bytes: number[]): Uint8Array {
  return Uint8Array.from(bytes);
}

function decodeUtf8(bytes: Uint8Array, decoder: TextDecoder): string {
  return decoder.decode(bytes);
}

interface AsciiBuffer {
  toString(encoding: 'latin1' | 'utf8'): string;
}

interface AsciiBufferConstructor {
  from(input: ArrayBuffer | Uint8Array | readonly number[], byteOffset?: number, length?: number): AsciiBuffer;
}

const runtimeBuffer = (globalThis as { Buffer?: AsciiBufferConstructor }).Buffer;

function asciiRangeToString(bytes: Uint8Array, start: number, end: number): string {
  if (runtimeBuffer) {
    return runtimeBuffer
      .from(bytes.buffer as ArrayBuffer, bytes.byteOffset + start, end - start)
      .toString('latin1');
  }
  let result = '';
  const blockSize = 8_192;
  for (let index = start; index < end; index += blockSize) {
    const blockEnd = Math.min(end, index + blockSize);
    result += String.fromCharCode(...bytes.subarray(index, blockEnd));
  }
  return result;
}

function asciiNumberArrayToString(bytes: number[]): string {
  if (runtimeBuffer) return runtimeBuffer.from(bytes).toString('latin1');
  let result = '';
  const blockSize = 8_192;
  for (let index = 0; index < bytes.length; index += blockSize) {
    result += String.fromCharCode(...bytes.slice(index, index + blockSize));
  }
  return result;
}

function normalizeChunk(chunk: Chunk): Uint8Array {
  if (typeof chunk === 'string') return new TextEncoder().encode(chunk);
  if (chunk instanceof Uint8Array) return chunk;
  if (chunk instanceof ArrayBuffer) return new Uint8Array(chunk);
  if (ArrayBuffer.isView(chunk)) {
    return new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength);
  }
  throw new TypeError('Jsonnet stream chunks must be Uint8Array, ArrayBuffer, or ArrayBufferView');
}

class CanonicalStringDataSink implements CanonicalSink {
  private buffered: string[] = [];
  private bufferedLength = 0;
  private streaming = false;
  private pending = '';
  private sequence = 0;
  private readonly emitData: (event: { type: 'string:data'; id: number; sequence: number; data: string }) => void;
  private readonly id: number;
  private readonly dataLimit: number;
  private readonly valueLimit: number;

  constructor(
    emitData: (event: { type: 'string:data'; id: number; sequence: number; data: string }) => void,
    id: number,
    dataLimit = 32_768,
    valueLimit = 65_536,
  ) {
    this.emitData = emitData;
    this.id = id;
    this.dataLimit = dataLimit;
    this.valueLimit = valueLimit;
  }

  append(text: string): void {
    if (!this.streaming) {
      this.buffered.push(text);
      this.bufferedLength += text.length;
      if (this.bufferedLength >= this.valueLimit) {
        this.streaming = true;
        const joined = this.buffered.join('');
        this.buffered = [];
        this.bufferedLength = 0;
        this.emitCanonical(joined);
      }
      return;
    }
    this.emitCanonical(text);
  }

  finish(): string | undefined {
    if (!this.streaming) return this.buffered.join('');
    if (this.pending.length > 0) {
      this.emitData({ type: 'string:data', id: this.id, sequence: this.sequence++, data: this.pending });
      this.pending = '';
    }
    return undefined;
  }

  private emitCanonical(text: string): void {
    this.pending += text;
    while (this.pending.length >= this.dataLimit) {
      let cut = this.dataLimit;
      if (isHighSurrogateCodeUnit(this.pending.charCodeAt(cut - 1))) cut -= 1;
      const data = this.pending.slice(0, cut);
      this.pending = this.pending.slice(cut);
      this.emitData({ type: 'string:data', id: this.id, sequence: this.sequence++, data });
    }
  }
}

export class JsonnetStreamParser {
  private readonly onEvent: (event: JsonnetEvent) => void;
  private readonly emitTokensOption: boolean;
  private readonly literalValueLimit: number;

  private mode: Mode = 'code';
  private offset = 0;
  private line = 1;
  private column = 0;
  private failed: JsonnetStreamError | null = null;
  private finished = false;

  private nextEventId = 0;
  private nextBracketId = 0;
  private nextLiteralId = 0;
  private nextTextId = 0;
  private nextFieldId = 0;
  private nextDeclarationId = 0;
  private nextBindingId = 0;
  private nextConditionalId = 0;

  private stack: Frame[] = [];
  private conditionals: ConditionalState[] = [];
  private localScopes: LocalContext[] = [];
  private functionPending = false;

  private identifierBytes: number[] = [];
  private identifierStart: SourcePosition | null = null;
  private identifierHasNonAscii = false;
  private numberBytes: number[] = [];
  private numberState: 'integer' | 'fraction-pending' | 'fraction' | 'exponent-pending' | 'exponent-sign-pending' | 'exponent' = 'integer';
  private numberStart: SourcePosition | null = null;
  private operatorText = '';
  private operatorStart: SourcePosition | null = null;
  private colonCount = 0;
  private colonStart: SourcePosition | null = null;
  private pipeCount = 0;
  private pipeStart: SourcePosition | null = null;
  private slashStart: SourcePosition | null = null;
  private atStart: SourcePosition | null = null;

  private comment: CommentState | null = null;
  private literal: LiteralState | null = null;
  private textBlock: TextBlockState | null = null;

  constructor(options: JsonnetStreamParserOptions = {}) {
    this.onEvent = options.onEvent ?? (() => undefined);
    this.emitTokensOption = options.emitTokens ?? true;
    this.literalValueLimit = options.literalValueLimit ?? 65_536;
    this.emit({ type: 'document:start', loc: this.position() });
  }

  push(chunk: Chunk): this {
    if (this.failed) throw this.failed;
    if (this.finished) throw this.makeError('already-finished', 'Parser has already been finished', this.position());
    const bytes = normalizeChunk(chunk);
    if (bytes.length === 0) return this;

    let index = 0;
    try {
      while (index < bytes.length) {
        switch (this.mode) {
          case 'code':
            index = this.scanCode(bytes, index);
            break;
          case 'identifier':
            index = this.scanIdentifier(bytes, index);
            break;
          case 'number':
            index = this.scanNumber(bytes, index);
            break;
          case 'operator':
            index = this.scanOperator(bytes, index);
            break;
          case 'colonRun':
            index = this.scanColonRunContinuation(bytes, index);
            break;
          case 'pipeRun':
            index = this.scanPipeRun(bytes, index);
            break;
          case 'slashPending':
            index = this.scanSlashPending(bytes, index);
            break;
          case 'atSign':
            index = this.scanAtSign(bytes, index);
            break;
          case 'lineComment':
            index = this.scanLineComment(bytes, index);
            break;
          case 'blockComment':
            index = this.scanBlockComment(bytes, index);
            break;
          case 'escapedString':
            index = this.scanEscapedString(bytes, index);
            break;
          case 'verbatimString':
            index = this.scanVerbatimString(bytes, index);
            break;
          case 'textHeader':
            index = this.scanTextHeader(bytes, index);
            break;
          case 'textBody':
            index = this.scanTextBody(bytes, index);
            break;
          default:
            throw this.makeError('internal', `Unexpected parser mode: ${this.mode}`, this.position());
        }
      }
    } catch (error) {
      if (error instanceof JsonnetStreamError) {
        this.failed = error;
        throw error;
      }
      const wrapped = this.makeError('internal', error instanceof Error ? error.message : String(error), this.position(), {
        cause: error,
      });
      this.failed = wrapped;
      throw wrapped;
    }
    return this;
  }

  finish(): this {
    if (this.failed) throw this.failed;
    if (this.finished) return this;
    try {
      this.finalizePartialTokenAtEnd();

      if (this.mode === 'lineComment' && this.comment) this.flushLineCommentAtEnd();
      if (this.mode === 'blockComment' && this.comment) {
        throw this.makeError('unterminated-comment', 'Unterminated block comment', this.comment.start, {
          startOffset: this.comment.start.offset,
        });
      }
      if (this.mode === 'escapedString' && this.literal) {
        throw this.makeError('unterminated-string', 'Unterminated escaped string', this.literal.start, {
          startOffset: this.literal.start.offset,
        });
      }
      if (this.mode === 'verbatimString' && this.literal) {
        if (this.literal.quotePending) this.closePendingVerbatimQuote();
        else throw this.makeError('unterminated-string', 'Unterminated verbatim string', this.literal.start, { startOffset: this.literal.start.offset });
      }
      if (this.mode === 'textHeader' || this.mode === 'textBody') {
        const block = this.textBlock;
        throw this.makeError('text-block-unclosed', 'Unterminated text block: missing closing ||| line', block?.start ?? this.position(), {
          startOffset: block?.start.offset,
        });
      }
      if (this.mode === 'atSign' && this.atStart) {
        throw this.makeError('unexpected-token', 'Expected a quote after verbatim string prefix @', this.atStart);
      }
      if (this.stack.length > 0) {
        const frame = this.stack[this.stack.length - 1];
        throw this.makeError('unclosed-bracket', `Unclosed ${frame.kind} bracket`, frame.start, {
          startOffset: frame.start.offset,
        });
      }
      this.closeAllConditionals(this.position());
      this.emit({ type: 'document:end', loc: this.position() });
      this.finished = true;
      this.mode = 'done';
    } catch (error) {
      if (error instanceof JsonnetStreamError) {
        this.failed = error;
        throw error;
      }
      const wrapped = this.makeError('internal', error instanceof Error ? error.message : String(error), this.position(), { cause: error });
      this.failed = wrapped;
      throw wrapped;
    }
    return this;
  }

  get isFailed(): boolean {
    return this.failed !== null;
  }

  write(chunk: Chunk): this {
    return this.push(chunk);
  }

  end(chunk?: Chunk): this {
    if (chunk !== undefined) this.push(chunk);
    return this.finish();
  }

  private emit(event: JsonnetEvent): void {
    this.onEvent(event);
  }

  private emitToken(
    tokenType: JsonnetEvent extends { type: 'token' } ? 'identifier' | 'keyword' | 'number' | 'operator' | 'punctuation' : never,
    text: string,
    start: SourcePosition,
    end: SourcePosition,
  ): void {
    if (this.emitTokensOption) this.emit({ type: 'token', tokenType, text, start, end });
  }

  private position(): SourcePosition {
    return { offset: this.offset, line: this.line, column: this.column + 1, byteColumn: this.column };
  }

  private advance(byte: number): void {
    this.offset += 1;
    if (byte === 10) {
      this.line += 1;
      this.column = 0;
    } else {
      this.column += 1;
    }
  }

  private makeError(
    code: JsonnetErrorCode,
    message: string,
    loc: SourcePosition,
    details: { startOffset?: number; relatedOffset?: number; cause?: unknown } = {},
  ): JsonnetStreamError {
    return new JsonnetStreamError(code, message, loc, details);
  }

  private errorAt(
    code: JsonnetErrorCode,
    message: string,
    loc: SourcePosition,
    details: { startOffset?: number; relatedOffset?: number } = {},
  ): JsonnetStreamError {
    return this.makeError(code, message, loc, details);
  }

  private topFrame(): Frame | undefined {
    return this.stack[this.stack.length - 1];
  }

  private topObjectFrame(): Frame | undefined {
    for (let index = this.stack.length - 1; index >= 0; index -= 1) {
      const frame = this.stack[index];
      if (frame.kind === 'object') return frame;
      if (frame.kind === 'array' || frame.role === 'function-params' || frame.role === 'field-params') return undefined;
    }
    return undefined;
  }

  private scanCode(chunk: Uint8Array, index: number): number {
    while (index < chunk.length && this.mode === 'code') {
      const byte = chunk[index];
      if (isWhitespaceByte(byte)) {
        this.advance(byte);
        index += 1;
        continue;
      }

      const start = this.position();

      if (byte === 35) {
        return this.startLineComment(chunk, index, start, '#', 1);
      }

      if (byte === 47) {
        if (index + 1 < chunk.length) {
          const next = chunk[index + 1];
          if (next === 47) return this.startLineComment(chunk, index, start, '//', 2);
          if (next === 42) return this.startBlockComment(chunk, index, start);
        } else {
          this.slashStart = start;
          this.mode = 'slashPending';
          this.advance(byte);
          return index + 1;
        }
        return this.beginOperatorRun(chunk, index, start, '/');
      }

      if (byte === 34 || byte === 39) {
        return this.startEscapedString(chunk, index, start, byte);
      }

      if (byte === 64) {
        this.atStart = start;
        this.mode = 'atSign';
        this.advance(byte);
        return index + 1;
      }

      if (byte === 124) {
        return this.beginPipeRun(chunk, index, start);
      }

      if (isIdentifierStart(byte)) {
        this.identifierStart = start;
        this.identifierBytes = [byte];
        this.identifierHasNonAscii = byte >= 128;
        this.mode = 'identifier';
        this.advance(byte);
        return this.scanIdentifier(chunk, index + 1);
      }

      if (byte >= 48 && byte <= 57) {
        this.numberStart = start;
        this.numberBytes = [byte];
        this.numberState = 'integer';
        this.mode = 'number';
        this.advance(byte);
        return this.scanNumber(chunk, index + 1);
      }

      if (byte === 58) {
        this.colonStart = start;
        this.colonCount = 1;
        this.mode = 'colonRun';
        this.advance(byte);
        return this.scanColonRunContinuation(chunk, index + 1);
      }

      if (byte === 123 || byte === 125 || byte === 91 || byte === 93 || byte === 40 || byte === 41 || byte === 44 || byte === 59 || byte === 46) {
        index = this.handlePunctuation(byte, start, index);
        continue;
      }

      if (OPERATOR_BYTES.has(byte)) {
        return this.beginOperatorRun(chunk, index, start, String.fromCharCode(byte));
      }

      throw this.errorAt('unexpected-character', `Unexpected byte 0x${byte.toString(16)} at ${start.line}:${start.column}`, start);
    }
    return index;
  }

  private startLineComment(
    chunk: Uint8Array,
    index: number,
    start: SourcePosition,
    marker: '//' | '#',
    prefixLength: number,
  ): number {
    this.advance(chunk[index]);
    let nextIndex = index + 1;
    if (prefixLength === 2) {
      this.advance(chunk[nextIndex]);
      nextIndex += 1;
    }
    this.comment = { style: 'line', marker, start, parts: [], length: 0, blockStar: false };
    this.mode = 'lineComment';
    return this.scanLineComment(chunk, nextIndex);
  }

  private startBlockComment(chunk: Uint8Array, index: number, start: SourcePosition): number {
    this.advance(chunk[index]);
    this.advance(chunk[index + 1]);
    this.comment = { style: 'block', marker: '/*', start, parts: [], length: 0, blockStar: false };
    this.mode = 'blockComment';
    return this.scanBlockComment(chunk, index + 2);
  }

  private appendCommentRange(comment: CommentState, chunk: Uint8Array, start: number, end: number): void {
    if (end <= start) return;
    comment.parts.push(chunk.slice(start, end));
    comment.length += end - start;
  }

  private decodeComment(comment: CommentState): string {
    const combined = new Uint8Array(comment.length);
    let offset = 0;
    for (const part of comment.parts) {
      combined.set(part, offset);
      offset += part.length;
    }
    return new TextDecoder('utf-8').decode(combined);
  }

  private emitComment(comment: CommentState, end: SourcePosition): void {
    this.emit({ type: 'comment', style: comment.style, marker: comment.marker, text: this.decodeComment(comment), start: comment.start, end });
  }

  private scanLineComment(chunk: Uint8Array, index: number): number {
    const comment = this.comment;
    if (!comment) return index;
    const runStart = index;
    while (index < chunk.length) {
      const byte = chunk[index];
      if (byte === 10) {
        this.appendCommentRange(comment, chunk, runStart, index);
        const end = this.position();
        this.emitComment(comment, end);
        this.advance(byte);
        this.comment = null;
        this.mode = 'code';
        return index + 1;
      }
      this.advance(byte);
      index += 1;
    }
    this.appendCommentRange(comment, chunk, runStart, index);
    return index;
  }

  private flushLineCommentAtEnd(): void {
    const comment = this.comment;
    if (!comment) return;
    this.emitComment(comment, this.position());
    this.comment = null;
    this.mode = 'code';
  }

  private scanBlockComment(chunk: Uint8Array, index: number): number {
    const comment = this.comment;
    if (!comment) return index;
    let runStart = index;
    while (index < chunk.length) {
      const byte = chunk[index];
      if (comment.blockStar) {
        if (byte === 47) {
          this.emitComment(comment, this.position());
          this.advance(byte);
          this.comment = null;
          this.mode = 'code';
          return index + 1;
        }
        comment.blockStar = false;
        comment.parts.push(new Uint8Array([42]));
        comment.length += 1;
      }
      if (byte === 42) {
        this.appendCommentRange(comment, chunk, runStart, index);
        this.advance(byte);
        index += 1;
        comment.blockStar = true;
        runStart = index;
        continue;
      }
      this.advance(byte);
      index += 1;
    }
    this.appendCommentRange(comment, chunk, runStart, index);
    return index;
  }

  private beginOperatorRun(chunk: Uint8Array, index: number, start: SourcePosition, first: string): number {
    this.operatorStart = start;
    this.operatorText = first;
    this.mode = 'operator';
    if (first.length === 1) this.advance(first.charCodeAt(0));
    return this.scanOperator(chunk, index + 1);
  }

  private scanOperator(chunk: Uint8Array, index: number): number {
    while (index < chunk.length && this.mode === 'operator') {
      const byte = chunk[index];
      if (!OPERATOR_BYTES.has(byte)) break;
      this.operatorText += String.fromCharCode(byte);
      this.advance(byte);
      index += 1;
    }
    if (index < chunk.length) return this.completeOperator(index);
    return index;
  }

  private completeOperator(index: number): number {
    const text = this.operatorText;
    const start = this.operatorStart ?? this.position();
    const end = this.position();
    this.emitToken('operator', text, start, end);
    this.handleOperatorText(text, start, end);
    this.operatorText = '';
    this.operatorStart = null;
    this.mode = 'code';
    return index;
  }

  private completeOperatorAtEnd(): void {
    this.completeOperator(this.offset);
  }

  private handleOperatorText(text: string, start: SourcePosition, end: SourcePosition): void {
    if (text === '=') {
      const scope = this.localScopes[this.localScopes.length - 1];
      if (scope && scope.phase === 'after-name' || scope?.phase === 'after-params') {
        scope.phase = 'value';
      }
      const member = this.topObjectFrame()?.object.member;
      if (member?.kind === 'local' && (member.phase === 'name' || member.phase === 'after-name' || member.phase === 'after-params')) {
        member.phase = 'value';
      }
      return;
    }
    if (text === '+') {
      const frame = this.topObjectFrame();
      const member = frame?.object.member;
      if (member?.kind === 'field' && (member.phase === 'after-name' || member.phase === 'after-params')) {
        member.merge = true;
        member.phase = 'operator-plus';
      }
    }
    void start;
    void end;
  }

  private scanColonRunContinuation(chunk: Uint8Array, index: number): number {
    while (index < chunk.length && chunk[index] === 58) {
      const byteStart = this.position();
      this.colonCount += 1;
      if (this.colonCount === 4) {
        throw this.errorAt('invalid-visibility', 'Visibility operator may contain at most three colons (:, ::, :::)', byteStart, {
          startOffset: this.colonStart?.offset,
        });
      }
      this.advance(58);
      index += 1;
    }
    if (index < chunk.length) return this.completeColonRun(index);
    return index;
  }

  private completeColonRun(index: number): number {
    const count = this.colonCount;
    const start = this.colonStart ?? this.position();
    const end = this.position();
    const text = ':'.repeat(count);
    this.emitToken('operator', text, start, end);
    this.handleColonOperator(text, start, end);
    this.colonCount = 0;
    this.colonStart = null;
    this.mode = 'code';
    return index;
  }

  private completeColonRunAtEnd(): void {
    this.completeColonRun(this.offset);
  }

  private handleColonOperator(text: string, start: SourcePosition, end: SourcePosition): void {
    const frame = this.topObjectFrame();
    const member = frame?.object.member;
    const expecting =
      member?.kind === 'field' &&
      (member.phase === 'after-name' || member.phase === 'after-params' || member.phase === 'operator-plus');
    if (!frame || !member || !expecting) return;

    const visibility: Visibility = countToVisibility(text.length);
    member.visibility = visibility;
    member.operator = `${member.merge ? '+' : ''}${text}`;
    member.operatorStart = start;
    member.operatorEnd = end;
    member.phase = 'value';
    const fieldId = ++this.nextFieldId;
    member.fieldId = fieldId;
    this.emit({
      type: 'object:field',
      phase: 'start',
      id: fieldId,
      objectId: frame.id,
      name: member.name ?? null,
      nameComputed: Boolean(member.nameComputed),
      visibility,
      merge: Boolean(member.merge),
      operator: member.operator,
      start: member.nameStart ?? start,
      operatorStart: start,
      operatorEnd: end,
    });
  }

  private beginPipeRun(chunk: Uint8Array, index: number, start: SourcePosition): number {
    this.pipeStart = start;
    this.pipeCount = 1;
    this.mode = 'pipeRun';
    this.advance(chunk[index]);
    return this.scanPipeRun(chunk, index + 1);
  }

  private scanPipeRun(chunk: Uint8Array, index: number): number {
    while (index < chunk.length && this.mode === 'pipeRun') {
      if (chunk[index] !== 124) break;
      this.pipeCount += 1;
      this.advance(124);
      index += 1;
      if (this.pipeCount === 3) {
        this.beginTextBlock();
        return index;
      }
    }
    if (index < chunk.length) return this.completePipeRun(index);
    return index;
  }

  private completePipeRun(index: number): number {
    const text = '|'.repeat(this.pipeCount);
    const start = this.pipeStart ?? this.position();
    const end = this.position();
    this.emitToken('operator', text, start, end);
    this.pipeCount = 0;
    this.pipeStart = null;
    this.mode = 'code';
    return index;
  }

  private completePipeRunAtEnd(): void {
    this.completePipeRun(this.offset);
  }

  private scanSlashPending(chunk: Uint8Array, index: number): number {
    if (index >= chunk.length) return index;
    const byte = chunk[index];
    const start = this.slashStart ?? this.position();
    if (byte === 47) {
      this.slashStart = null;
      this.comment = { style: 'line', marker: '//', start, parts: [], length: 0, blockStar: false };
      this.mode = 'lineComment';
      this.advance(byte);
      return this.scanLineComment(chunk, index + 1);
    }
    if (byte === 42) {
      this.slashStart = null;
      this.comment = { style: 'block', marker: '/*', start, parts: [], length: 0, blockStar: false };
      this.mode = 'blockComment';
      this.advance(byte);
      return this.scanBlockComment(chunk, index + 1);
    }
    const end = this.position();
    this.emitToken('operator', '/', start, end);
    this.slashStart = null;
    this.mode = 'code';
    return index;
  }

  private completeSlashPendingAtEnd(): void {
    if (!this.slashStart) return;
    this.emitToken('operator', '/', this.slashStart, this.position());
    this.slashStart = null;
    this.mode = 'code';
  }

  private scanAtSign(chunk: Uint8Array, index: number): number {
    if (index >= chunk.length) return index;
    const byte = chunk[index];
    if (byte === 34 || byte === 39) {
      const start = this.atStart ?? this.position();
      this.atStart = null;
      this.advance(byte);
      return this.startVerbatimString(chunk, index + 1, start, byte);
    }
    throw this.errorAt('unexpected-token', "Expected a single or double quote after '@'", this.position());
  }

  private scanIdentifier(chunk: Uint8Array, index: number): number {
    const start = this.identifierStart ?? this.position();
    while (index < chunk.length && isIdentifierPart(chunk[index])) {
      this.identifierBytes.push(chunk[index]);
      if (chunk[index] >= 128) this.identifierHasNonAscii = true;
      this.advance(chunk[index]);
      index += 1;
    }
    if (index < chunk.length) return this.completeIdentifier(index);
    return index;
  }

  private completeIdentifier(index: number): number {
    const bytes = bytesToUint8(this.identifierBytes);
    const text = this.identifierHasNonAscii ? new TextDecoder('utf-8').decode(bytes) : asciiNumberArrayToString(this.identifierBytes);
    const start = this.identifierStart ?? this.position();
    const end = this.position();
    const keyword = KEYWORDS.has(text) ? text : null;
    this.emitToken(keyword ? 'keyword' : 'identifier', text, start, end);
    if (keyword) this.handleKeyword(keyword, start, end);
    else this.handleIdentifierName(text, start, end);
    this.identifierBytes = [];
    this.identifierStart = null;
    this.identifierHasNonAscii = false;
    this.mode = 'code';
    return index;
  }

  private completeIdentifierAtEnd(): void {
    this.completeIdentifier(this.offset);
  }

  private handleIdentifierName(name: string, start: SourcePosition, end: SourcePosition): void {
    const comprehensionFrame = this.topFrame();
    if (comprehensionFrame?.comprehension?.variablePending && this.stack[this.stack.length - 1] === comprehensionFrame) {
      const comprehension = comprehensionFrame.comprehension;
      comprehension.variablePending = false;
      comprehension.phase = 'iterable';
      this.emit({ type: 'comprehension', phase: 'binding', id: comprehension.id, name, start, end });
      return;
    }

    const scope = this.localScopes[this.localScopes.length - 1];
    if (scope && scope.phase === 'name') {
      scope.name = name;
      scope.nameStart = start;
      scope.nameEnd = end;
      scope.phase = 'after-name';
      this.emit({ type: 'binding', phase: 'start', id: scope.bindingId, declarationId: scope.id, name, start, end });
      return;
    }

    const frame = this.topObjectFrame();
    const member = frame?.object.member;
    if (frame && member?.kind === 'local' && member.phase === 'name') {
      member.name = name;
      member.nameStart = start;
      member.nameEnd = end;
      member.phase = 'after-name';
      this.emit({ type: 'binding', phase: 'start', id: member.bindingId!, declarationId: member.declarationId!, name, start, end });
      return;
    }

    if (frame && (!member || member.kind === 'field' && member.phase === 'start')) {
      frame.object.member = {
        kind: 'field',
        phase: 'after-name',
        name,
        nameStart: start,
        nameEnd: end,
      };
    }
  }

  private handleKeyword(keyword: string, start: SourcePosition, end: SourcePosition): void {
    switch (keyword) {
      case 'local':
        this.beginLocalDeclaration(start);
        break;
      case 'function':
        this.functionPending = true;
        this.emit({ type: 'function', phase: 'start', id: ++this.nextEventId, start });
        break;
      case 'if':
        this.beginConditional(start);
        this.beginComprehensionFilterIfPossible(start);
        break;
      case 'then':
        this.setConditionalBranch('then', start);
        break;
      case 'else':
        this.setConditionalBranch('else', start);
        break;
      case 'for':
        this.beginComprehensionClause(start);
        break;
      case 'in':
        this.handleComprehensionIn(start);
        break;
      case 'assert':
        this.beginAssertMember(start);
        break;
      default:
        break;
    }
    void end;
  }

  private beginLocalDeclaration(start: SourcePosition): void {
    const objectFrame = this.topObjectFrame();
    const member = objectFrame?.object.member;
    if (objectFrame && (!member || member.kind === 'assert' || (member.kind === 'field' && member.phase === 'start'))) {
      const declarationId = ++this.nextDeclarationId;
      const bindingId = ++this.nextBindingId;
      objectFrame.object.member = {
        kind: 'local',
        phase: 'name',
        declarationId,
        bindingId,
      };
      this.emit({ type: 'declaration', phase: 'start', id: declarationId, scope: 'object', kind: 'local', start });
      return;
    }

    const declarationId = ++this.nextDeclarationId;
    const bindingId = ++this.nextBindingId;
    this.localScopes.push({ id: declarationId, depth: this.stack.length, phase: 'name', bindingId });
    this.emit({ type: 'declaration', phase: 'start', id: declarationId, scope: this.stack.length === 0 ? 'root' : 'expression', kind: 'local', start });
  }

  private beginAssertMember(start: SourcePosition): void {
    const frame = this.topObjectFrame();
    if (frame && (!frame.object.member || frame.object.member.kind === 'assert')) {
      frame.object.member = { kind: 'assert', phase: 'value' };
      this.emit({ type: 'assert', phase: 'start', id: ++this.nextEventId, start });
    }
  }

  private beginConditional(start: SourcePosition): void {
    const id = ++this.nextConditionalId;
    this.conditionals.push({ id, start, depth: this.stack.length, branch: 'condition' });
    this.emit({ type: 'conditional', phase: 'start', id, start });
    this.emit({ type: 'conditional', phase: 'branch', id, branch: 'condition', start });
  }

  private setConditionalBranch(branch: 'then' | 'else', loc: SourcePosition): void {
    const conditional = this.conditionals[this.conditionals.length - 1];
    if (conditional) conditional.branch = branch;
    this.emit({ type: 'conditional', phase: 'branch', id: conditional?.id ?? ++this.nextConditionalId, branch, start: loc });
  }

  private closeConditionalsAtDepth(depth: number, end: SourcePosition): void {
    while (this.conditionals.length > 0) {
      const conditional = this.conditionals[this.conditionals.length - 1];
      if (conditional.depth !== depth) break;
      this.conditionals.pop();
      this.emit({ type: 'conditional', phase: 'end', id: conditional.id, start: conditional.start, end });
    }
  }

  private closeAllConditionals(end: SourcePosition): void {
    while (this.conditionals.length > 0) {
      const conditional = this.conditionals.pop()!;
      this.emit({ type: 'conditional', phase: 'end', id: conditional.id, start: conditional.start, end });
    }
  }

  private beginComprehensionClause(start: SourcePosition): void {
    const frame = this.topFrame();
    if (!frame || (frame.kind !== 'array' && frame.kind !== 'object')) {
      throw this.errorAt('unexpected-token', "'for' is only valid inside an array or object comprehension", start);
    }
    if (!frame.comprehension) {
      frame.comprehension = {
        id: ++this.nextEventId,
        start,
        container: frame.kind,
        clauseCount: 0,
        variablePending: false,
        phase: 'binding',
      };
      this.emit({ type: 'comprehension', phase: 'start', id: frame.comprehension.id, container: frame.kind, start });
    }
    const comprehension = frame.comprehension;
    comprehension.clauseCount += 1;
    comprehension.variablePending = true;
    comprehension.phase = 'binding';
    this.emit({ type: 'comprehension', phase: 'clause', id: comprehension.id, clause: comprehension.clauseCount, start });
  }

  private handleComprehensionIn(start: SourcePosition): void {
    const frame = this.topFrame();
    const comprehension = frame?.comprehension;
    if (!comprehension) return;
    comprehension.phase = 'iterable';
    this.emit({ type: 'comprehension', phase: 'in', id: comprehension.id, start });
  }

  private beginComprehensionFilterIfPossible(start: SourcePosition): void {
    const frame = this.topFrame();
    const comprehension = frame?.comprehension;
    if (!comprehension || this.stack[this.stack.length - 1] !== frame) return;
    if (comprehension.phase !== 'iterable' && comprehension.phase !== 'filter') return;
    comprehension.phase = 'filter';
    this.emit({ type: 'comprehension', phase: 'filter', id: comprehension.id, start });
  }

  private scanNumber(chunk: Uint8Array, index: number): number {
    while (index < chunk.length && this.mode === 'number') {
      const byte = chunk[index];
      switch (this.numberState) {
        case 'integer':
          if (byte >= 48 && byte <= 57) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
          } else if (byte === 46) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
            this.numberState = 'fraction-pending';
          } else if (byte === 101 || byte === 69) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
            this.numberState = 'exponent-pending';
          } else {
            return this.completeNumber(index);
          }
          break;
        case 'fraction-pending':
          if (byte >= 48 && byte <= 57) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
            this.numberState = 'fraction';
          } else {
            this.numberBytes.pop();
            return this.completeNumber(index);
          }
          break;
        case 'fraction':
          if (byte >= 48 && byte <= 57) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
          } else if (byte === 101 || byte === 69) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
            this.numberState = 'exponent-pending';
          } else {
            return this.completeNumber(index);
          }
          break;
        case 'exponent-pending':
          if (byte === 43 || byte === 45) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
            this.numberState = 'exponent-sign-pending';
          } else if (byte >= 48 && byte <= 57) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
            this.numberState = 'exponent';
          } else {
            throw this.errorAt('invalid-number', 'Expected digits after exponent', this.position(), {
              startOffset: this.numberStart?.offset,
            });
          }
          break;
        case 'exponent-sign-pending':
          if (byte >= 48 && byte <= 57) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
            this.numberState = 'exponent';
          } else {
            throw this.errorAt('invalid-number', 'Expected digits after exponent sign', this.position(), {
              startOffset: this.numberStart?.offset,
            });
          }
          break;
        case 'exponent':
          if (byte >= 48 && byte <= 57) {
            this.numberBytes.push(byte);
            this.advance(byte);
            index += 1;
          } else {
            return this.completeNumber(index);
          }
          break;
      }
    }
    return index;
  }

  private completeNumber(index: number): number {
    const text = asciiNumberArrayToString(this.numberBytes);
    const start = this.numberStart ?? this.position();
    const end = this.position();
    this.emitToken('number', text, start, end);
    this.numberBytes = [];
    this.numberStart = null;
    this.numberState = 'integer';
    this.mode = 'code';
    return index;
  }

  private completeNumberAtEnd(): void {
    if (this.numberState === 'integer' || this.numberState === 'fraction') this.completeNumber(this.offset);
    else throw this.makeError('invalid-number', 'Incomplete numeric literal', this.numberStart ?? this.position(), {
      startOffset: this.numberStart?.offset,
    });
  }

  private handlePunctuation(byte: number, start: SourcePosition, index: number): number {
    this.advance(byte);
    const end = this.position();
    if (byte === 123 || byte === 91 || byte === 40) {
      this.openBracket(byte, start, end);
      return index + 1;
    }
    if (byte === 125 || byte === 93 || byte === 41) {
      this.closeBracket(byte, start, end);
      return index + 1;
    }
    if (byte === 44) this.handleComma(start);
    if (byte === 59) this.handleSemicolon(start);
    this.emitToken('punctuation', String.fromCharCode(byte), start, end);
    return index + 1;
  }

  private openBracket(byte: number, start: SourcePosition, end: SourcePosition): void {
    const id = ++this.nextBracketId;
    const parent = this.topFrame();
    let kind: Frame['kind'];
    let role: ExpressionRole;

    if (byte === 123) {
      kind = 'object';
      role = 'object';
    } else if (byte === 91) {
      kind = 'array';
      role = 'array';
      const object = parent?.kind === 'object' ? parent.object : undefined;
      if (object && (!object.member || object.member.kind === 'field' && object.member.phase === 'start')) {
        object.member = { kind: 'field', phase: 'computed-name', nameComputed: true };
        role = 'computed-key';
      }
    } else {
      kind = 'paren';
      if (this.functionPending) {
        role = 'function-params';
        this.functionPending = false;
      } else if (parent?.kind === 'object' && parent.object.member?.kind === 'field' && parent.object.member.phase === 'after-name') {
        role = 'field-params';
        parent.object.member.phase = 'after-params';
        parent.object.member.params = true;
      } else {
        role = 'group';
      }
    }

    const frame: Frame = { id, kind, role, start };
    if (kind === 'object') frame.object = { member: null };
    this.stack.push(frame);
    this.emitToken('punctuation', String.fromCharCode(byte), start, end);
    this.emit({
      type: 'expression:start',
      id,
      kind: kind === 'paren' ? 'parameters' : kind,
      role,
      depth: this.stack.length - 1,
      start,
    });
  }

  private closeBracket(byte: number, start: SourcePosition, end: SourcePosition): void {
    const top = this.topFrame();
    const expected = byte === 125 ? 'object' : byte === 93 ? 'array' : 'paren';
    if (!top || top.kind !== expected) {
      const actual = top ? `${top.kind} opened at ${top.start.line}:${top.start.column}` : 'no open bracket';
      throw this.errorAt('bracket-mismatch', `Expected closing ${expected} but found '${String.fromCharCode(byte)}' (${actual})`, start, {
        startOffset: top?.start.offset,
      });
    }

    this.closeConditionalsAtDepth(this.stack.length, start);
    const frame = this.stack.pop()!;

    if (byte === 125) {
      const member = frame.object?.member;
      if (member?.kind === 'field' && member.phase === 'value' && member.fieldId !== undefined) {
        this.emit({ type: 'object:field', phase: 'end', id: member.fieldId, objectId: frame.id, name: member.name ?? null, nameComputed: Boolean(member.nameComputed), start: member.nameStart ?? frame.start, end: start });
      } else if (member?.kind === 'local' && member.declarationId !== undefined) {
        if (member.bindingId !== undefined && member.name) {
          this.emit({ type: 'binding', phase: 'end', id: member.bindingId, declarationId: member.declarationId, name: member.name, start: member.nameStart ?? start, end: start });
        }
        this.emit({ type: 'declaration', phase: 'end', id: member.declarationId, scope: 'object', kind: 'local', start: member.nameStart ?? frame.start, end: start });
      }
      if (frame.comprehension) this.emitComprehensionEnd(frame.comprehension, start);
    }

    if (byte === 93 && frame.role === 'computed-key') {
      const parent = this.topObjectFrame();
      const member = parent?.object.member;
      if (member?.kind === 'field' && member.phase === 'computed-name') member.phase = 'after-name';
    }

    this.emitToken('punctuation', String.fromCharCode(byte), start, end);
    this.emit({ type: 'expression:end', id: frame.id, kind: frame.kind === 'paren' ? 'parameters' : frame.kind, role: frame.role, depth: this.stack.length, start: frame.start, end });
  }

  private emitComprehensionEnd(comprehension: ComprehensionState, end: SourcePosition): void {
    this.emit({ type: 'comprehension', phase: 'end', id: comprehension.id, container: comprehension.container, start: comprehension.start, end });
  }

  private handleComma(start: SourcePosition): void {
    const depth = this.stack.length;
    const localScope = this.localScopes[this.localScopes.length - 1];
    if (localScope && localScope.depth === depth && localScope.phase === 'value') {
      this.emit({ type: 'binding', phase: 'end', id: localScope.bindingId, declarationId: localScope.id, name: localScope.name ?? '', start: localScope.nameStart ?? start, end: start });
      localScope.phase = 'name';
      localScope.name = undefined;
      localScope.nameStart = undefined;
      localScope.nameEnd = undefined;
      this.closeConditionalsAtDepth(depth, start);
      return;
    }

    this.closeConditionalsAtDepth(depth, start);
    const frame = this.topFrame();
    if (frame?.kind === 'object') {
      const member = frame.object?.member;
      if (member?.kind === 'field' && member.phase === 'value' && member.fieldId !== undefined) {
        this.emit({ type: 'object:field', phase: 'end', id: member.fieldId, objectId: frame.id, name: member.name ?? null, nameComputed: Boolean(member.nameComputed), start: member.nameStart ?? frame.start, end: start });
      } else if (member?.kind === 'local' && member.declarationId !== undefined) {
        if (member.bindingId !== undefined && member.name) {
          this.emit({ type: 'binding', phase: 'end', id: member.bindingId, declarationId: member.declarationId, name: member.name, start: member.nameStart ?? start, end: start });
        }
        this.emit({ type: 'declaration', phase: 'end', id: member.declarationId, scope: 'object', kind: 'local', start: member.nameStart ?? frame.start, end: start });
      }
      frame.object!.member = null;
    }
  }

  private handleSemicolon(start: SourcePosition): void {
    const depth = this.stack.length;
    const localScope = this.localScopes[this.localScopes.length - 1];
    if (localScope && localScope.depth === depth) {
      if (localScope.phase === 'value' && localScope.name) {
        this.emit({ type: 'binding', phase: 'end', id: localScope.bindingId, declarationId: localScope.id, name: localScope.name, start: localScope.nameStart ?? start, end: start });
      }
      this.emit({ type: 'declaration', phase: 'end', id: localScope.id, scope: depth === 0 ? 'root' : 'expression', kind: 'local', start: localScope.nameStart ?? start, end: start });
      this.localScopes.pop();
      this.closeConditionalsAtDepth(depth, start);
    }
  }

  private startEscapedString(chunk: Uint8Array, index: number, start: SourcePosition, quote: number): number {
    const id = ++this.nextLiteralId;
    const sink = new CanonicalStringDataSink((event) => this.emit(event), id, this.literalValueLimit / 2, this.literalValueLimit);
    const literal: LiteralState = {
      id,
      form: 'escaped',
      quote,
      start,
      mode: 'raw',
      unicodeRemaining: 0,
      unicodeValue: 0,
      highSurrogate: null,
      expectLowSurrogate: false,
      decoder: new TextDecoder('utf-8'),
      sink,
    };
    this.literal = literal;
    this.mode = 'escapedString';
    this.emit({ type: 'string:start', id, form: 'escaped', quote: quote === 34 ? '"' : "'", start });
    this.advance(quote);
    return this.scanEscapedString(chunk, index + 1);
  }

  private scanEscapedString(chunk: Uint8Array, index: number): number {
    const literal = this.literal;
    if (!literal) return index;
    while (index < chunk.length && this.mode === 'escapedString') {
      const byte = chunk[index];
      const loc = this.position();

      if (literal.mode === 'unicode') {
        if (literal.unicodeRemaining > 0) {
          const digit = hexDigitValue(byte);
          if (digit < 0) {
            throw this.errorAt('invalid-unicode-escape', 'Expected four hexadecimal digits in \\u escape', loc, {
              startOffset: literal.unicodeStart?.offset,
            });
          }
          literal.unicodeValue = literal.unicodeValue * 16 + digit;
          literal.unicodeRemaining -= 1;
          this.advance(byte);
          index += 1;
          if (literal.unicodeRemaining === 0) this.completeUnicodeEscape(literal);
          continue;
        }
        literal.mode = 'raw';
      }

      if (literal.mode === 'escape') {
        const escapeStart = literal.escapeStart ?? loc;
        if (byte === 117) {
          literal.mode = 'unicode';
          literal.unicodeStart = escapeStart;
          literal.unicodeRemaining = 4;
          literal.unicodeValue = 0;
          this.advance(byte);
          index += 1;
          continue;
        }
        const mapped = SIMPLE_ESCAPES[byte];
        if (mapped === undefined) {
          throw this.errorAt('invalid-escape', `Invalid escape sequence \\${String.fromCharCode(byte)}`, loc, {
            startOffset: escapeStart.offset,
          });
        }
        literal.sink.append(mapped);
        literal.mode = 'raw';
        this.advance(byte);
        index += 1;
        continue;
      }

      if (literal.expectLowSurrogate) {
        if (byte === 92) {
          literal.mode = 'escape';
          literal.escapeStart = loc;
          this.advance(byte);
          index += 1;
          continue;
        }
        throw this.errorAt('invalid-surrogate', 'High surrogate \\u escape must be immediately followed by a low surrogate \\u escape', literal.highSurrogateStart ?? loc, {
          startOffset: literal.highSurrogateStart?.offset,
        });
      }

      if (byte === 92) {
        literal.mode = 'escape';
        literal.escapeStart = loc;
        this.advance(byte);
        index += 1;
        continue;
      }

      if (byte === literal.quote) {
        const closeStart = loc;
        const value = this.closeEscapedLiteral(literal);
        this.advance(byte);
        index += 1;
        const end = this.position();
        this.emit({
          type: 'string:end',
          id: literal.id,
          form: 'escaped',
          quote: literal.quote === 34 ? '"' : "'",
          value,
          start: literal.start,
          end,
        });
        this.handleCompletedFieldName(literal.start, end, value);
        this.literal = null;
        this.mode = 'code';
        void closeStart;
        return index;
      }

      const runStart = index;
      let runHasNonAscii = false;
      while (index < chunk.length) {
        const current = chunk[index];
        if (current === 92 || current === literal.quote) break;
        if (current >= 128) runHasNonAscii = true;
        this.advance(current);
        index += 1;
      }
      const decoded = runHasNonAscii
        ? literal.decoder.decode(chunk.subarray(runStart, index), { stream: true })
        : asciiRangeToString(chunk, runStart, index);
      if (decoded.length > 0) literal.sink.append(decoded);
    }
    return index;
  }

  private completeUnicodeEscape(literal: LiteralState): void {
    const codeUnit = literal.unicodeValue;
    const escapeStart = literal.unicodeStart ?? literal.start;
    if (literal.expectLowSurrogate) {
      if (isLowSurrogateCodeUnit(codeUnit)) {
        literal.sink.append(String.fromCharCode(literal.highSurrogate ?? 0, codeUnit));
        literal.highSurrogate = null;
        literal.expectLowSurrogate = false;
        literal.highSurrogateStart = undefined;
        literal.mode = 'raw';
        return;
      }
      throw this.errorAt('invalid-surrogate', 'Expected a low surrogate (\\uDC00..\\uDFFF) after high surrogate', literal.highSurrogateStart ?? escapeStart, {
        startOffset: literal.highSurrogateStart?.offset,
        relatedOffset: escapeStart.offset,
      });
    }
    if (isHighSurrogateCodeUnit(codeUnit)) {
      literal.highSurrogate = codeUnit;
      literal.expectLowSurrogate = true;
      literal.highSurrogateStart = escapeStart;
      literal.mode = 'raw';
      return;
    }
    if (isLowSurrogateCodeUnit(codeUnit)) {
      throw this.errorAt('invalid-surrogate', 'Lone low surrogate \\u escape is not valid', escapeStart, { startOffset: escapeStart.offset });
    }
    literal.sink.append(String.fromCharCode(codeUnit));
    literal.mode = 'raw';
  }

  private closeEscapedLiteral(literal: LiteralState): string | undefined {
    if (literal.expectLowSurrogate && literal.highSurrogateStart) {
      throw this.errorAt('invalid-surrogate', 'High surrogate \\u escape is missing its low surrogate pair', literal.highSurrogateStart, {
        startOffset: literal.highSurrogateStart.offset,
      });
    }
    const tail = literal.decoder.decode();
    if (tail.length > 0) literal.sink.append(tail);
    return literal.sink.finish();
  }

  private startVerbatimString(chunk: Uint8Array, index: number, start: SourcePosition, quote: number): number {
    const id = ++this.nextLiteralId;
    const sink = new CanonicalStringDataSink((event) => this.emit(event), id, this.literalValueLimit / 2, this.literalValueLimit);
    const literal: LiteralState = {
      id,
      form: 'verbatim',
      quote,
      start,
      mode: 'raw',
      unicodeRemaining: 0,
      unicodeValue: 0,
      highSurrogate: null,
      expectLowSurrogate: false,
      decoder: new TextDecoder('utf-8'),
      sink,
    };
    this.literal = literal;
    this.mode = 'verbatimString';
    this.emit({ type: 'string:start', id, form: 'verbatim', quote: quote === 34 ? '"' : "'", start });
    return this.scanVerbatimString(chunk, index);
  }

  private scanVerbatimString(chunk: Uint8Array, index: number): number {
    const literal = this.literal;
    if (!literal) return index;

    if (literal.quotePending) {
      if (index >= chunk.length) return index;
      const byte = chunk[index];
      if (byte === literal.quote) {
        this.advance(byte);
        index += 1;
        literal.quotePending = undefined;
        literal.sink.append(String.fromCharCode(literal.quote));
      } else {
        const pending = literal.quotePending;
        literal.quotePending = undefined;
        const value = literal.sink.finish();
        this.emit({
          type: 'string:end',
          id: literal.id,
          form: 'verbatim',
          quote: literal.quote === 34 ? '"' : "'",
          value,
          start: literal.start,
          end: pending.end,
        });
        this.handleCompletedFieldName(literal.start, pending.end, value);
        this.literal = null;
        this.mode = 'code';
        return index;
      }
    }

    while (index < chunk.length && this.mode === 'verbatimString') {
      const byte = chunk[index];
      if (byte === literal.quote) {
        const closeStart = this.position();
        if (index + 1 < chunk.length && chunk[index + 1] === literal.quote) {
          this.advance(byte);
          index += 1;
          this.advance(chunk[index]);
          index += 1;
          literal.sink.append(String.fromCharCode(literal.quote));
          continue;
        }
        this.advance(byte);
        index += 1;
        if (index === chunk.length) {
          literal.quotePending = { start: closeStart, end: this.position() };
          return index;
        }
        const value = literal.sink.finish();
        const end = this.position();
        this.emit({
          type: 'string:end',
          id: literal.id,
          form: 'verbatim',
          quote: literal.quote === 34 ? '"' : "'",
          value,
          start: literal.start,
          end,
        });
        this.handleCompletedFieldName(literal.start, end, value);
        this.literal = null;
        this.mode = 'code';
        return index;
      }

      const runStart = index;
      let runHasNonAscii = false;
      while (index < chunk.length) {
        const current = chunk[index];
        if (current === literal.quote) break;
        if (current >= 128) runHasNonAscii = true;
        this.advance(current);
        index += 1;
      }
      const decoded = runHasNonAscii
        ? literal.decoder.decode(chunk.subarray(runStart, index), { stream: true })
        : asciiRangeToString(chunk, runStart, index);
      if (decoded.length > 0) literal.sink.append(decoded);
    }
    return index;
  }

  private closePendingVerbatimQuote(): void {
    const literal = this.literal;
    if (!literal?.quotePending) return;
    const pending = literal.quotePending;
    const tail = literal.decoder.decode();
    if (tail.length > 0) literal.sink.append(tail);
    const value = literal.sink.finish();
    this.emit({
      type: 'string:end',
      id: literal.id,
      form: 'verbatim',
      quote: literal.quote === 34 ? '"' : "'",
      value,
      start: literal.start,
      end: pending.end,
    });
    this.handleCompletedFieldName(literal.start, pending.end, value);
    this.literal = null;
    this.mode = 'code';
  }

  private handleCompletedFieldName(start: SourcePosition, end: SourcePosition, value: string | undefined): void {
    const frame = this.topObjectFrame();
    const member = frame?.object.member;
    if (!frame || !member || member.kind !== 'field' || member.phase !== 'start') return;
    frame.object.member = {
      kind: 'field',
      phase: 'after-name',
      name: value ?? null,
      nameStart: start,
      nameEnd: end,
    };
  }

  private beginTextBlock(): void {
    const start = this.pipeStart ?? this.position();
    const markerEnd = this.position();
    const block: TextBlockState = {
      id: ++this.nextTextId,
      start,
      markerEnd,
      stripFinalNewline: false,
      dashSeen: false,
      indent: null,
      lineBytes: [],
      lineStart: markerEnd,
      lineEnd: null,
      lineHasNonWhitespace: false,
      leadingWhitespace: [],
      linePhase: 'leading',
      beginsIndent: false,
      closePipes: 0,
      lineCount: 0,
      pendingLine: null,
      valueParts: [],
      valueLength: 0,
      collectingValue: true,
      decoder: new TextDecoder('utf-8'),
    };
    this.textBlock = block;
    this.pipeCount = 0;
    this.pipeStart = null;
    this.mode = 'textHeader';
  }

  private scanTextHeader(chunk: Uint8Array, index: number): number {
    const block = this.textBlock;
    if (!block) return index;
    while (index < chunk.length && this.mode === 'textHeader') {
      const byte = chunk[index];
      const loc = this.position();
      if (byte === 45 && !block.dashSeen) {
        block.dashSeen = true;
        block.stripFinalNewline = true;
        this.advance(byte);
        index += 1;
        continue;
      }
      if (byte === 10) {
        this.advance(byte);
        index += 1;
        block.lineStart = this.position();
        this.emit({
          type: 'text-block:start',
          id: block.id,
          marker: block.stripFinalNewline ? '|||-' : '|||',
          stripFinalNewline: block.stripFinalNewline,
          start: block.start,
          headerEnd: this.position(),
        });
        this.mode = 'textBody';
        return index;
      }
      if (byte === 32 || byte === 9 || byte === 13) {
        this.advance(byte);
        index += 1;
        continue;
      }
      throw this.errorAt('invalid-text-block-header', 'Text block opening must be ||| or |||- followed by optional whitespace and a newline', loc, {
        startOffset: block.start.offset,
      });
    }
    return index;
  }

  private scanTextBody(chunk: Uint8Array, index: number): number {
    const block = this.textBlock;
    if (!block) return index;
    while (index < chunk.length && this.mode === 'textBody') {
      const byte = chunk[index];
      const needsPosition = block.linePhase === 'leading' || block.linePhase === 'closing';
      const loc = needsPosition ? this.position() : undefined;
      const lineEndLoc = byte === 10 ? this.position() : undefined;
      block.lineBytes.push(byte);
      this.advance(byte);
      index += 1;

      if (byte === 10) {
        this.completeTextLine(block, lineEndLoc as SourcePosition);
        this.resetTextLine(block);
        continue;
      }
      this.noteTextByte(block, byte, loc);
      if (this.mode === 'code') return index;
    }
    return index;
  }

  private noteTextByte(block: TextBlockState, byte: number, loc?: SourcePosition): void {
    if (byte === 13 && block.linePhase === 'leading') return;
    const currentLoc = loc ?? this.position();

    if (block.linePhase === 'leading') {
      if (byte === 32 || byte === 9) {
        block.leadingWhitespace.push(byte);
        return;
      }
      block.linePhase = 'content';
      block.lineHasNonWhitespace = true;

      if (block.indent === null) {
        if (block.leadingWhitespace.length === 0) {
          throw this.errorAt('text-block-indentation', 'First non-empty text block line must have a non-empty whitespace indentation W', currentLoc, {
            startOffset: block.lineStart.offset,
          });
        }
        block.indent = block.leadingWhitespace.slice();
        this.emit({ type: 'text-block:indent', id: block.id, indent: this.indentToString(block.indent), byteLength: block.indent.length, loc: currentLoc });
      }

      block.beginsIndent = hasBytePrefix(block.leadingWhitespace, block.indent);
      if (!block.beginsIndent) {
        if (byte === 124) {
          block.linePhase = 'closing';
          block.closePipes = 1;
          block.closeStart = currentLoc;
        } else {
          throw this.errorAt('text-block-indentation', 'Text block line is indented less than the first non-empty line and is not the closing ||| line', currentLoc, {
            startOffset: block.lineStart.offset,
          });
        }
      }
      return;
    }

    if (block.linePhase === 'closing') {
      if (byte === 124) {
        block.closePipes += 1;
        if (block.closePipes === 3) this.closeTextBlock(block, currentLoc);
        return;
      }
      throw this.errorAt('text-block-closing', 'Closing text block line must contain optional whitespace followed by |||', currentLoc, {
        startOffset: block.closeStart?.offset,
      });
    }

    if (byte !== 32 && byte !== 9 && byte !== 13) block.lineHasNonWhitespace = true;
  }

  private indentToString(indent: number[]): string {
    return new TextDecoder('utf-8').decode(bytesToUint8(indent));
  }

  private completeTextLine(block: TextBlockState, lineEndLoc: SourcePosition): void {
    if (!block.lineHasNonWhitespace) {
      const rawLine = block.lineBytes;
      const hasCr = rawLine.length >= 2 && rawLine[rawLine.length - 2] === 13 && rawLine[rawLine.length - 1] === 10;
      const eol: '\n' | '\r\n' = hasCr ? '\r\n' : '\n';
      const record: TextLineRecord = {
        index: block.lineCount++,
        text: '',
        eol,
        start: block.lineStart,
        end: lineEndLoc,
      };
      this.queueTextLine(block, record);
      return;
    }

    if (!block.beginsIndent) {
      throw this.errorAt('text-block-closing', 'Text block line does not match indentation W and is not a valid closing line', lineEndLoc, {
        startOffset: block.lineStart.offset,
      });
    }

    let raw = block.lineBytes.slice();
    if (raw.length > 0 && raw[raw.length - 1] === 10) raw.pop();
    let eol: '\n' | '\r\n' = '\n';
    if (raw.length > 0 && raw[raw.length - 1] === 13) {
      eol = '\r\n';
      raw = raw.slice(0, -1);
    }
    const indentLength = block.indent?.length ?? 0;
    const dedented = bytesToUint8(raw.slice(indentLength));
    const text = decodeUtf8(dedented, block.decoder);
    const record: TextLineRecord = {
      index: block.lineCount++,
      text,
      eol,
      start: block.lineStart,
      end: lineEndLoc,
    };
    this.queueTextLine(block, record);
  }

  private resetTextLine(block: TextBlockState): void {
    block.lineBytes = [];
    block.lineStart = this.position();
    block.lineEnd = null;
    block.lineHasNonWhitespace = false;
    block.leadingWhitespace = [];
    block.linePhase = 'leading';
    block.beginsIndent = false;
    block.closePipes = 0;
    block.closeStart = undefined;
  }

  private queueTextLine(block: TextBlockState, record: TextLineRecord): void {
    if (block.pendingLine) this.commitTextLine(block, block.pendingLine, false);
    block.pendingLine = record;
  }

  private commitTextLine(block: TextBlockState, record: TextLineRecord, finalLine: boolean): void {
    const lineEnding = finalLine && block.stripFinalNewline ? null : record.eol;
    this.emit({
      type: 'text-block:line',
      id: block.id,
      index: record.index,
      text: record.text,
      lineEnding,
      final: finalLine,
      start: record.start,
      end: record.end,
    });
    if (block.collectingValue) {
      block.valueParts.push(record.text);
      block.valueLength += record.text.length;
      if (lineEnding) {
        block.valueParts.push(lineEnding);
        block.valueLength += lineEnding.length;
      }
      if (block.valueLength >= this.literalValueLimit) {
        block.collectingValue = false;
        block.valueParts = [];
        block.valueLength = 0;
      }
    }
  }

  private closeTextBlock(block: TextBlockState, closeLoc: SourcePosition): void {
    if (block.pendingLine) this.commitTextLine(block, block.pendingLine, true);
    const value = block.collectingValue ? block.valueParts.join('') : undefined;
    this.emit({ type: 'text-block:end', id: block.id, value, start: block.start, end: this.position() });
    this.textBlock = null;
    this.mode = 'code';
    void closeLoc;
  }

  private finalizePartialTokenAtEnd(): void {
    switch (this.mode) {
      case 'identifier':
        this.completeIdentifierAtEnd();
        break;
      case 'number':
        this.completeNumberAtEnd();
        break;
      case 'operator':
        this.completeOperatorAtEnd();
        break;
      case 'colonRun':
        this.completeColonRunAtEnd();
        break;
      case 'pipeRun':
        this.completePipeRunAtEnd();
        break;
      case 'slashPending':
        this.completeSlashPendingAtEnd();
        break;
      default:
        break;
    }
  }
}

function countToVisibility(count: number): Visibility {
  if (count === 1) return 'default';
  if (count === 2) return 'hidden';
  return 'forced';
}

function hasBytePrefix(bytes: number[], prefix: number[]): boolean {
  if (bytes.length < prefix.length) return false;
  for (let index = 0; index < prefix.length; index += 1) {
    if (bytes[index] !== prefix[index]) return false;
  }
  return true;
}

export function parseJsonnetEvents(source: Chunk, options: JsonnetStreamParserOptions = {}): JsonnetEvent[] {
  const events: JsonnetEvent[] = [];
  const parser = new JsonnetStreamParser({ ...options, onEvent: (event) => events.push(event) });
  parser.push(source);
  parser.finish();
  return events;
}

export function collectJsonnetEvents(chunks: Iterable<Chunk>, options: JsonnetStreamParserOptions = {}): JsonnetEvent[] {
  const events: JsonnetEvent[] = [];
  const parser = new JsonnetStreamParser({ ...options, onEvent: (event) => events.push(event) });
  for (const chunk of chunks) parser.push(chunk);
  parser.finish();
  return events;
}

export async function* streamJsonnetEvents(
  chunks: AsyncIterable<Chunk> | Iterable<Chunk>,
  options: JsonnetStreamParserOptions = {},
): AsyncGenerator<JsonnetEvent> {
  const queue: JsonnetEvent[] = [];
  let head = 0;
  const parser = new JsonnetStreamParser({
    ...options,
    onEvent: (event) => queue.push(event),
  });

  try {
    for await (const chunk of chunks) {
      parser.push(chunk);
      while (head < queue.length) yield queue[head++];
      if (head > 4096 && head * 2 > queue.length) {
        queue.splice(0, head);
        head = 0;
      }
    }
    parser.finish();
    while (head < queue.length) yield queue[head++];
  } catch (error) {
    throw error;
  }
}

export default JsonnetStreamParser;

export { JsonnetStreamParser as JsonnetParser };

export function createJsonnetStreamParser(options: JsonnetStreamParserOptions = {}): JsonnetStreamParser {
  return new JsonnetStreamParser(options);
}
