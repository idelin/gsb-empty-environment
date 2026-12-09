/**
 * Zero-dependency incremental parser for the jq filter language.
 *
 * The public entry point is {@link JqStreamParser}.  Feed arbitrary
 * `Uint8Array` slices with `push()` and read incremental token/node/
 * diagnostic batches.  {@link parseJq} is a small convenience collector for
 * callers that have the complete input.
 *
 * Chunk boundaries never change the resulting token stream or AST: lexical
 * state for split UTF-8 sequences, escapes, comments and nested `\(...)`
 * interpolations is retained between calls.
 */

export interface Position {
  /** One-based source line. */
  line: number;
  /** One-based Unicode code-point column. */
  column: number;
  /** Zero-based UTF-8 byte offset from the start of the source. */
  offset: number;
  /** Zero-based UTF-8 byte offset from the start of the current line. */
  byteColumn: number;
}

export interface Span {
  start: Position;
  end: Position;
}

export type DiagnosticSeverity = 'error' | 'warning';

export type DiagnosticCode =
  | 'invalid-utf8'
  | 'invalid-variable'
  | 'invalid-escape'
  | 'invalid-unicode-escape'
  | 'unpaired-surrogate'
  | 'unterminated-string'
  | 'unclosed-interpolation'
  | 'unclosed-bracket'
  | 'invalid-number'
  | 'invalid-binding'
  | 'invalid-object-key'
  | 'invalid-formal'
  | 'invalid-format'
  | 'dangling-pipe'
  | 'missing-operand'
  | 'unexpected-token'
  | 'expected-token'
  | 'expected-keyword'
  | 'expected-colon'
  | 'expected-semicolon'
  | 'expected-pipe'
  | 'expected-object-separator'
  | 'expected-array-separator'
  | 'expected-def-name'
  | 'internal-parser-error';

export interface Diagnostic extends Span {
  code: DiagnosticCode | string;
  message: string;
  severity: DiagnosticSeverity;
}

export type TokenType =
  | 'identifier'
  | 'variable'
  | 'format'
  | 'number'
  | 'string-start'
  | 'string-text'
  | 'string-escape'
  | 'interpolation-start'
  | 'interpolation-end'
  | 'string-end'
  | 'comment'
  | 'invalid'
  | 'eof'
  | '('
  | ')'
  | '{'
  | '}'
  | '['
  | ']'
  | ','
  | ';'
  | ':'
  | '?'
  | '.'
  | '..'
  | '|'
  | '//'
  | '='
  | '=='
  | '!='
  | '<'
  | '>'
  | '<='
  | '>='
  | '+'
  | '-'
  | '*'
  | '/'
  | '%'
  | '+='
  | '-='
  | '*='
  | '/='
  | '%='
  | '|='
  | '//='
  | '!'
  | '&'
  | '^'
  | '~';

export interface Token extends Span {
  type: TokenType;
  value: string;
  /** Identifier/variable/format name without the leading `$` or `@`. */
  name?: string;
  /** Decoded value for a string escape token. */
  decoded?: string;
}

export interface JqNode extends Span {
  type: string;
  [key: string]: unknown;
}

export interface StreamPushResult {
  tokens: Token[];
  nodes: JqNode[];
  programs: JqNode[];
  diagnostics: Diagnostic[];
}

export interface StreamParserHandlers {
  onToken?: (token: Token) => void;
  onNode?: (node: JqNode) => void;
  onProgram?: (program: JqNode) => void;
  onDiagnostic?: (diagnostic: Diagnostic) => void;
}

export type StreamChunk = Uint8Array | ArrayBuffer | ArrayLike<number>;

export interface ParseJqResult {
  tokens: Token[];
  nodes: JqNode[];
  programs: JqNode[];
  /** Convenience alias for `programs`. */
  ast: JqNode[];
  diagnostics: Diagnostic[];
}

const WAIT = Symbol('jq-stream-wait');
type ParserGenerator = Generator<symbol, JqNode | void, void>;

const ZERO_POSITION: Position = { line: 1, column: 1, offset: 0, byteColumn: 0 };

function clonePosition(position: Position): Position {
  return { ...position };
}

function emptyBatch(): StreamPushResult {
  return { tokens: [], nodes: [], programs: [], diagnostics: [] };
}

function compareDiagnostics(left: Diagnostic, right: Diagnostic): number {
  return (
    left.start.offset - right.start.offset ||
    left.end.offset - right.end.offset ||
    String(left.code).localeCompare(String(right.code)) ||
    left.message.localeCompare(right.message)
  );
}

function normalizeChunk(chunk: StreamChunk): Uint8Array {
  if (chunk instanceof Uint8Array) return chunk;
  if (chunk instanceof ArrayBuffer) return new Uint8Array(chunk);
  return Uint8Array.from(chunk);
}

function tokenLabel(token: Token): string {
  if (token.type === 'identifier') return token.value;
  if (token.type === 'variable') return `$${token.name ?? ''}`;
  if (token.type === 'format') return `@${token.name ?? ''}`;
  if (token.type === 'number') return `number ${token.value}`;
  if (token.type === 'string-start') return 'string';
  if (token.type === 'string-text' || token.type === 'string-escape') return 'string fragment';
  if (token.type === 'interpolation-start') return '\\(';
  if (token.type === 'interpolation-end') return ')';
  if (token.type === 'string-end') return '"';
  if (token.type === 'comment') return 'comment';
  if (token.type === 'eof') return 'end of input';
  return `'${token.value}'`;
}

function utf8SequenceLength(firstByte: number): number {
  if (firstByte < 0x80) return 1;
  if ((firstByte & 0xe0) === 0xc0) return 2;
  if ((firstByte & 0xf0) === 0xe0) return 3;
  if ((firstByte & 0xf8) === 0xf0) return 4;
  return 0;
}

function isContinuationByte(byte: number): boolean {
  return (byte & 0xc0) === 0x80;
}

function decodeUtf8(bytes: number[]): { codePoint: number; valid: boolean } {
  const first = bytes[0] ?? 0;
  if (bytes.length === 1) return { codePoint: first, valid: first < 0x80 };
  if (bytes.length === 2) {
    const second = bytes[1] ?? 0;
    if (first < 0xc2 || first > 0xdf || !isContinuationByte(second)) {
      return { codePoint: 0xfffd, valid: false };
    }
    return { codePoint: ((first & 0x1f) << 6) | (second & 0x3f), valid: true };
  }
  if (bytes.length === 3) {
    const second = bytes[1] ?? 0;
    const third = bytes[2] ?? 0;
    let valid = isContinuationByte(second) && isContinuationByte(third);
    if (first === 0xe0 && second < 0xa0) valid = false;
    if (first === 0xed && second > 0x9f) valid = false;
    if (first < 0xe0 || first > 0xef) valid = false;
    const codePoint = ((first & 0x0f) << 12) | ((second & 0x3f) << 6) | (third & 0x3f);
    return { codePoint, valid };
  }
  const second = bytes[1] ?? 0;
  const third = bytes[2] ?? 0;
  const fourth = bytes[3] ?? 0;
  let valid =
    isContinuationByte(second) && isContinuationByte(third) && isContinuationByte(fourth);
  if (first === 0xf0 && second < 0x90) valid = false;
  if (first === 0xf4 && second > 0x8f) valid = false;
  if (first < 0xf0 || first > 0xf4) valid = false;
  const codePoint =
    ((first & 0x07) << 18) |
    ((second & 0x3f) << 12) |
    ((third & 0x3f) << 6) |
    (fourth & 0x3f);
  return { codePoint, valid };
}

class Cursor {
  line = 1;
  column = 1;
  offset = 0;
  byteColumn = 0;

  snapshot(): Position {
    return {
      line: this.line,
      column: this.column,
      offset: this.offset,
      byteColumn: this.byteColumn,
    };
  }

  consume(byte: number): void {
    this.offset += 1;
    this.byteColumn += 1;
    if (byte === 0x0a) {
      this.line += 1;
      this.column = 1;
      this.byteColumn = 0;
    } else {
      this.column += 1;
    }
  }

  adjustForMultibyte(length: number): void {
    this.column -= length - 1;
  }
}

interface Utf8Pending {
  start: Position;
  expected: number;
  bytes: number[];
}

interface ActiveToken {
  kind: 'identifier' | 'variable' | 'format' | 'number';
  start: Position;
  text: string;
}

interface PendingOperator {
  start: Position;
  text: string;
}

interface CommentState {
  start: Position;
  text: string;
}

interface StringEscapeState {
  stage: 'backslash' | 'unicode';
  start: Position;
  hex: string[];
}

interface RootFrame {
  kind: 'root';
}

interface BracketFrame {
  kind: 'bracket';
  bracket: '(' | '[' | '{';
  start: Position;
}

interface InterpolationFrame {
  kind: 'interpolation';
  start: Position;
}

interface StringFrame {
  kind: 'string';
  start: Position;
  text: string;
  textStart: Position | null;
  escape: StringEscapeState | null;
  highSurrogate: number | null;
  highStart: Position | null;
  highEnd: Position | null;
}

type LexFrame = RootFrame | BracketFrame | InterpolationFrame | StringFrame;

const SIMPLE_STRING_ESCAPES: Record<number, string> = {
  0x22: '"',
  0x5c: '\\',
  0x2f: '/',
  0x62: '\b',
  0x66: '\f',
  0x6e: '\n',
  0x72: '\r',
  0x74: '\t',
};

function isIdentifierStartCodePoint(codePoint: number): boolean {
  return (
    codePoint === 0x5f ||
    (codePoint >= 0x41 && codePoint <= 0x5a) ||
    (codePoint >= 0x61 && codePoint <= 0x7a) ||
    codePoint >= 0x80
  );
}

function isIdentifierPartAscii(byte: number): boolean {
  return (
    byte === 0x5f ||
    (byte >= 0x30 && byte <= 0x39) ||
    (byte >= 0x41 && byte <= 0x5a) ||
    (byte >= 0x61 && byte <= 0x7a)
  );
}

function isHexDigit(byte: number): boolean {
  return (
    (byte >= 0x30 && byte <= 0x39) ||
    (byte >= 0x41 && byte <= 0x46) ||
    (byte >= 0x61 && byte <= 0x66)
  );
}

function hexValue(byte: number): number {
  if (byte >= 0x30 && byte <= 0x39) return byte - 0x30;
  if (byte >= 0x41 && byte <= 0x46) return byte - 0x41 + 10;
  return byte - 0x61 + 10;
}

/** Stateless lexical scanner.  Its mutable state is the incremental boundary. */
export class JqLexer {
  private readonly onToken: (token: Token) => void;
  private readonly onDiagnostic: (diagnostic: Diagnostic) => void;

  private data: Uint8Array = new Uint8Array(0);
  private index = 0;
  private readonly cursor = new Cursor();
  private frames: LexFrame[] = [{ kind: 'root' }];
  private active: ActiveToken | null = null;
  private pendingOperator: PendingOperator | null = null;
  private comment: CommentState | null = null;
  private utf8Pending: Utf8Pending | null = null;

  constructor(
    onToken: (token: Token) => void,
    onDiagnostic: (diagnostic: Diagnostic) => void,
  ) {
    this.onToken = onToken;
    this.onDiagnostic = onDiagnostic;
  }

  getPosition(): Position {
    return this.cursor.snapshot();
  }

  feed(chunk: StreamChunk): void {
    this.data = normalizeChunk(chunk);
    this.index = 0;
    while (this.index < this.data.length) {
      if (this.utf8Pending) {
        this.stepPendingUtf8();
        continue;
      }
      const start = this.cursor.snapshot();
      const byte = this.data[this.index] ?? 0;
      if (byte < 0x80) {
        this.index += 1;
        this.cursor.consume(byte);
        this.stepAscii(byte, start);
      } else {
        this.stepLeadUtf8(byte, start);
      }
    }
  }

  finish(): void {
    if (this.utf8Pending) {
      const pending = this.utf8Pending;
      this.utf8Pending = null;
      this.report(
        'invalid-utf8',
        'Truncated or invalid UTF-8 sequence at end of input',
        pending.start,
        this.cursor.snapshot(),
      );
    }
    if (this.comment) this.flushComment(this.cursor.snapshot());
    this.finishPendingOperator(this.cursor.snapshot());

    const frame = this.topFrame();
    if (frame.kind === 'string' && frame.escape) {
      const escape = frame.escape;
      if (escape.stage === 'backslash') {
        this.report(
          'invalid-escape',
          'Invalid string escape: expected an escape character after backslash',
          escape.start,
          this.cursor.snapshot(),
        );
      } else {
        this.report(
          'invalid-unicode-escape',
          'Incomplete \\uXXXX Unicode escape',
          escape.start,
          this.cursor.snapshot(),
        );
      }
      frame.escape = null;
    }
    this.finishActive(this.cursor.snapshot());
  }

  private report(
    code: DiagnosticCode | string,
    message: string,
    start: Position,
    end: Position,
  ): void {
    this.onDiagnostic({
      code,
      message,
      severity: 'error',
      start: clonePosition(start),
      end: clonePosition(end),
    });
  }

  private emit(token: Token): void {
    this.onToken(token);
  }

  private emitToken(
    type: TokenType,
    value: string,
    start: Position,
    end: Position,
    extra: Partial<Token> = {},
  ): void {
    this.emit({
      type,
      value,
      start,
      end,
      ...extra,
    });
  }

  private topFrame(): LexFrame {
    return this.frames[this.frames.length - 1] ?? { kind: 'root' };
  }

  private peekNextByte(): number | undefined {
    return this.index < this.data.length ? this.data[this.index] : undefined;
  }

  private consumeNextByte(): number {
    const byte = this.data[this.index] ?? 0;
    this.index += 1;
    this.cursor.consume(byte);
    return byte;
  }

  private stepLeadUtf8(firstByte: number, start: Position): void {
    const length = utf8SequenceLength(firstByte);
    this.index += 1;
    this.cursor.consume(firstByte);
    if (length === 0) {
      this.report('invalid-utf8', 'Invalid UTF-8 leading byte', start, this.cursor.snapshot());
      this.dispatchCodePoint(0xfffd, start);
      return;
    }
    const continuationNeeded = length - 1;
    if (this.index + continuationNeeded > this.data.length) {
      this.utf8Pending = { start, expected: length, bytes: [firstByte] };
      return;
    }
    const bytes = [firstByte];
    for (let i = 0; i < continuationNeeded; i += 1) {
      bytes.push(this.consumeNextByte());
    }
    const decoded = decodeUtf8(bytes);
    this.cursor.adjustForMultibyte(length);
    if (!decoded.valid) {
      this.report('invalid-utf8', 'Invalid UTF-8 sequence', start, this.cursor.snapshot());
    }
    this.dispatchCodePoint(decoded.valid ? decoded.codePoint : 0xfffd, start);
  }

  private stepPendingUtf8(): void {
    const pending = this.utf8Pending;
    if (!pending) return;
    const byte = this.consumeNextByte();
    pending.bytes.push(byte);
    if (pending.bytes.length < pending.expected) return;
    this.utf8Pending = null;
    const decoded = decodeUtf8(pending.bytes);
    this.cursor.adjustForMultibyte(pending.expected);
    if (!decoded.valid) {
      this.report(
        'invalid-utf8',
        'Invalid UTF-8 sequence',
        pending.start,
        this.cursor.snapshot(),
      );
    }
    this.dispatchCodePoint(decoded.valid ? decoded.codePoint : 0xfffd, pending.start);
  }

  private stepAscii(byte: number, start: Position): void {
    if (this.comment) {
      this.stepComment(byte, start);
      return;
    }
    const frame = this.topFrame();
    if (frame.kind === 'string') {
      this.stepStringAscii(byte, start, frame);
      return;
    }
    this.stepCodeAscii(byte, start);
  }

  private stepComment(byte: number, start: Position): void {
    const comment = this.comment;
    if (!comment) return;
    comment.text += String.fromCharCode(byte);
    if (byte === 0x0a) this.flushComment(this.cursor.snapshot());
    void start;
  }

  private flushComment(end: Position): void {
    const comment = this.comment;
    if (!comment) return;
    this.comment = null;
    this.emitToken('comment', comment.text, comment.start, end);
  }

  private finishActive(end: Position): void {
    const active = this.active;
    if (!active) return;
    this.active = null;
    const token: Token = {
      type: active.kind,
      value: active.text,
      start: active.start,
      end,
    };
    if (active.kind === 'variable') token.name = active.text.slice(1);
    if (active.kind === 'format') token.name = active.text.slice(1);
    this.emit(token);
  }

  private stepCodeAscii(byte: number, start: Position): void {
    if (this.pendingOperator) {
      if (this.continuePendingOperator(byte)) return;
      this.finishPendingOperator(start);
    }
    if (this.active) {
      if (this.continueActiveAscii(byte)) return;
      this.finishActive(start);
    }
    this.scanCodeToken(byte, start);
  }

  private beginPendingOperator(start: Position, text: string): void {
    this.pendingOperator = { start, text };
  }

  private finishPendingOperator(end: Position): void {
    const pending = this.pendingOperator;
    if (!pending) return;
    this.pendingOperator = null;
    this.emitToken(pending.text as TokenType, pending.text, pending.start, end);
  }

  private continuePendingOperator(byte: number): boolean {
    const pending = this.pendingOperator;
    if (!pending) return false;
    const extended = pending.text + String.fromCharCode(byte);
    const validPrefixes = new Set<string>([
      '|=',
      '//',
      '//=',
      '/=',
      '==',
      '!=',
      '<=',
      '>=',
      '+=',
      '-=',
      '*=',
      '%=',
      '..',
    ]);
    if (validPrefixes.has(extended)) {
      pending.text = extended;
      return true;
    }
    return false;
  }

  private continueActiveAscii(byte: number): boolean {
    const active = this.active;
    if (!active) return false;
    if (active.kind === 'identifier' || active.kind === 'variable' || active.kind === 'format') {
      if (isIdentifierPartAscii(byte)) {
        active.text += String.fromCharCode(byte);
        return true;
      }
      return false;
    }
    if (byte >= 0x30 && byte <= 0x39) {
      active.text += String.fromCharCode(byte);
      return true;
    }
    if (byte === 0x2e && !active.text.includes('.')) {
      active.text += '.';
      return true;
    }
    if ((byte === 0x65 || byte === 0x45) && !/[eE]/.test(active.text)) {
      active.text += String.fromCharCode(byte);
      return true;
    }
    if ((byte === 0x2b || byte === 0x2d) && /[eE]$/.test(active.text)) {
      active.text += String.fromCharCode(byte);
      return true;
    }
    return false;
  }

  private dispatchCodePoint(codePoint: number, start: Position): void {
    if (this.comment) {
      this.comment.text += String.fromCodePoint(codePoint);
      return;
    }
    const frame = this.topFrame();
    if (frame.kind === 'string') {
      if (frame.escape) {
        this.stepStringEscapeCodePoint(codePoint, start, frame);
      } else {
        this.appendStringCodePoint(frame, codePoint, start);
      }
      return;
    }
    if (this.active) {
      if (isIdentifierStartCodePoint(codePoint)) {
        this.active.text += String.fromCodePoint(codePoint);
        return;
      }
      this.finishActive(start);
    }
    if (isIdentifierStartCodePoint(codePoint)) {
      this.active = { kind: 'identifier', start, text: String.fromCodePoint(codePoint) };
      return;
    }
    const text = String.fromCodePoint(codePoint);
    this.report('invalid-character', `Unexpected character ${text}`, start, this.cursor.snapshot());
    this.emitToken('invalid', text, start, this.cursor.snapshot());
  }

  private scanCodeToken(byte: number, start: Position): void {
    const end = () => this.cursor.snapshot();

    if (byte === 0x20 || byte === 0x09 || byte === 0x0a || byte === 0x0d || byte === 0x0b || byte === 0x0c) {
      return;
    }
    if (byte === 0x23) {
      this.comment = { start, text: '#' };
      return;
    }
    if (byte === 0x22) {
      this.openString(start);
      return;
    }
    if (byte === 0x24) {
      this.active = { kind: 'variable', start, text: '$' };
      return;
    }
    if (byte === 0x40) {
      this.active = { kind: 'format', start, text: '@' };
      return;
    }
    if ((byte >= 0x41 && byte <= 0x5a) || (byte >= 0x61 && byte <= 0x7a) || byte === 0x5f) {
      this.active = { kind: 'identifier', start, text: String.fromCharCode(byte) };
      return;
    }
    if (byte >= 0x30 && byte <= 0x39) {
      this.active = { kind: 'number', start, text: String.fromCharCode(byte) };
      return;
    }

    switch (byte) {
      case 0x28:
        this.frames.push({ kind: 'bracket', bracket: '(', start });
        this.emitToken('(', '(', start, end());
        return;
      case 0x29:
        this.closeBracket(')', ')', start);
        return;
      case 0x7b:
        this.frames.push({ kind: 'bracket', bracket: '{', start });
        this.emitToken('{', '{', start, end());
        return;
      case 0x7d:
        this.closeBracket('}', '}', start);
        return;
      case 0x5b:
        this.frames.push({ kind: 'bracket', bracket: '[', start });
        this.emitToken('[', '[', start, end());
        return;
      case 0x5d:
        this.closeBracket(']', ']', start);
        return;
      case 0x2c:
        this.emitToken(',', ',', start, end());
        return;
      case 0x3b:
        this.emitToken(';', ';', start, end());
        return;
      case 0x3a:
        this.emitToken(':', ':', start, end());
        return;
      case 0x3f:
        this.emitToken('?', '?', start, end());
        return;
      case 0x2e:
        this.beginPendingOperator(start, '.');
        return;
      case 0x7c:
        this.beginPendingOperator(start, '|');
        return;
      case 0x2f:
        this.beginPendingOperator(start, '/');
        return;
      case 0x3d:
        this.beginPendingOperator(start, '=');
        return;
      case 0x21:
        this.beginPendingOperator(start, '!');
        return;
      case 0x3c:
        this.beginPendingOperator(start, '<');
        return;
      case 0x3e:
        this.beginPendingOperator(start, '>');
        return;
      case 0x2b:
        this.beginPendingOperator(start, '+');
        return;
      case 0x2d:
        this.beginPendingOperator(start, '-');
        return;
      case 0x2a:
        this.beginPendingOperator(start, '*');
        return;
      case 0x25:
        this.beginPendingOperator(start, '%');
        return;
      case 0x26:
        this.emitToken('&', '&', start, end());
        return;
      case 0x5e:
        this.emitToken('^', '^', start, end());
        return;
      case 0x7e:
        this.emitToken('~', '~', start, end());
        return;
      default: {
        const text = String.fromCharCode(byte);
        this.report('unexpected-character', `Unexpected character ${text}`, start, end());
        this.emitToken('invalid', text, start, end());
      }
    }
  }

  private closeBracket(type: TokenType, value: string, start: Position): void {
    const frame = this.topFrame();
    if (type === ')' && frame.kind === 'interpolation') {
      this.emitToken('interpolation-end', ')', start, this.cursor.snapshot());
      this.frames.pop();
      return;
    }
    this.emitToken(type, value, start, this.cursor.snapshot());
    if (frame.kind === 'bracket') {
      const expectedClose = frame.bracket === '(' ? ')' : frame.bracket === '[' ? ']' : '}';
      if (expectedClose === type) this.frames.pop();
    }
  }

  private openString(start: Position): void {
    this.frames.push({
      kind: 'string',
      start,
      text: '',
      textStart: null,
      escape: null,
      highSurrogate: null,
      highStart: null,
      highEnd: null,
    });
    this.emitToken('string-start', '"', start, this.cursor.snapshot());
  }

  private appendStringAscii(frame: StringFrame, byte: number, start: Position): void {
    if (frame.text.length === 0) frame.textStart = start;
    frame.text += String.fromCharCode(byte);
  }

  private appendStringCodePoint(frame: StringFrame, codePoint: number, start: Position): void {
    if (frame.text.length === 0) frame.textStart = start;
    frame.text += String.fromCodePoint(codePoint);
  }

  private flushStringText(frame: StringFrame, end: Position): void {
    if (frame.text.length === 0) return;
    this.emitToken('string-text', frame.text, frame.textStart ?? frame.start, end);
    frame.text = '';
    frame.textStart = null;
  }

  private stepStringAscii(byte: number, start: Position, frame: StringFrame): void {
    if (frame.escape) {
      this.stepStringEscapeAscii(byte, start, frame);
      return;
    }
    if (byte === 0x5c) {
      this.flushStringText(frame, start);
      frame.escape = { stage: 'backslash', start, hex: [] };
      return;
    }
    if (byte === 0x22) {
      this.flushStringText(frame, start);
      this.emitToken('string-end', '"', start, this.cursor.snapshot());
      if (this.topFrame() === frame) this.frames.pop();
      return;
    }
    this.appendStringAscii(frame, byte, start);
  }

  private stepStringEscapeCodePoint(
    codePoint: number,
    start: Position,
    frame: StringFrame,
  ): void {
    const escape = frame.escape;
    if (!escape) return;
    this.report(
      'invalid-escape',
      `Invalid string escape after backslash: U+${codePoint.toString(16).toUpperCase()}`,
      escape.start,
      this.cursor.snapshot(),
    );
    frame.escape = null;
    this.appendStringCodePoint(frame, codePoint, start);
  }

  private stepStringEscapeAscii(byte: number, start: Position, frame: StringFrame): void {
    const escape = frame.escape;
    if (!escape) return;

    if (escape.stage === 'backslash') {
      if (byte === 0x28) {
        this.emitToken(
          'interpolation-start',
          '\\(',
          escape.start,
          this.cursor.snapshot(),
        );
        frame.escape = null;
        this.frames.push({ kind: 'interpolation', start: escape.start });
        return;
      }
      if (byte === 0x75) {
        escape.stage = 'unicode';
        escape.hex = [];
        return;
      }
      const decoded = SIMPLE_STRING_ESCAPES[byte];
      if (decoded !== undefined) {
        const raw = `\\${String.fromCharCode(byte)}`;
        this.emitToken('string-escape', raw, escape.start, this.cursor.snapshot(), { decoded });
        frame.escape = null;
        return;
      }
      this.report(
        'invalid-escape',
        `Invalid string escape "\\${String.fromCharCode(byte)}"`,
        escape.start,
        this.cursor.snapshot(),
      );
      this.emitToken(
        'string-escape',
        `\\${String.fromCharCode(byte)}`,
        escape.start,
        this.cursor.snapshot(),
        { decoded: String.fromCharCode(byte) },
      );
      frame.escape = null;
      return;
    }

    if (isHexDigit(byte)) {
      escape.hex.push(String.fromCharCode(byte));
      if (escape.hex.length < 4) return;
      const hex = escape.hex.join('');
      const codePoint = Number.parseInt(hex, 16);
      const raw = `\\u${hex}`;
      const end = this.cursor.snapshot();
      let decoded = String.fromCharCode(codePoint);
      if (codePoint >= 0xd800 && codePoint <= 0xdbff) {
        frame.highSurrogate = codePoint;
        frame.highStart = clonePosition(escape.start);
        frame.highEnd = clonePosition(end);
      } else if (codePoint >= 0xdc00 && codePoint <= 0xdfff) {
        if (frame.highSurrogate !== null) {
          decoded = String.fromCharCode(frame.highSurrogate, codePoint);
          frame.highSurrogate = null;
          frame.highStart = null;
          frame.highEnd = null;
        } else {
          this.report(
            'unpaired-surrogate',
            'Low Unicode surrogate escape without a preceding high surrogate',
            escape.start,
            end,
          );
        }
      } else if (frame.highSurrogate !== null) {
        this.report(
          'unpaired-surrogate',
          'High Unicode surrogate escape is not followed by a low surrogate',
          frame.highStart ?? escape.start,
          frame.highEnd ?? end,
        );
        frame.highSurrogate = null;
        frame.highStart = null;
        frame.highEnd = null;
      }
      this.emitToken('string-escape', raw, escape.start, end, { decoded });
      frame.escape = null;
      return;
    }

    this.report(
      'invalid-unicode-escape',
      `Expected four hexadecimal digits in \\u escape but found ${tokenLabel({
        type: 'identifier',
        value: String.fromCharCode(byte),
        start,
        end: this.cursor.snapshot(),
      })}`,
      escape.start,
      this.cursor.snapshot(),
    );
    frame.escape = null;
    this.appendStringAscii(frame, byte, start);
  }
}

class ParseAbort extends Error {
  readonly diagnostic: Diagnostic;

  constructor(diagnostic: Diagnostic) {
    super(diagnostic.message);
    this.name = 'ParseAbort';
    this.diagnostic = diagnostic;
  }
}

const OPEN_BRACKETS = new Set<TokenType>(['(', '[', '{']);
const CLOSE_BRACKETS = new Set<TokenType>([')', ']', '}']);
const ASSIGNMENT_OPERATORS = new Set<TokenType>([
  '=',
  '+=',
  '-=',
  '*=',
  '/=',
  '%=',
  '|=',
  '//=',
]);

function infixPrecedence(token: Token): number | null {
  if (token.type === '|') return 1;
  if (token.type === ',') return 2;
  if (ASSIGNMENT_OPERATORS.has(token.type)) return 3;
  if (token.type === '//') return 4;
  if (token.type === 'identifier' && token.value === 'or') return 5;
  if (token.type === 'identifier' && token.value === 'and') return 6;
  if (token.type === '==' || token.type === '!=') return 7;
  if (token.type === '<' || token.type === '>' || token.type === '<=' || token.type === '>=') {
    return 8;
  }
  if (token.type === '+' || token.type === '-') return 9;
  if (token.type === '*' || token.type === '/' || token.type === '%') return 10;
  return null;
}

function startsExpression(token: Token): boolean {
  switch (token.type) {
    case 'identifier':
    case 'variable':
    case 'format':
    case 'number':
    case 'string-start':
    case 'interpolation-start':
    case '(':
    case '[':
    case '{':
    case '.':
    case '..':
    case '+':
    case '-':
      return true;
    default:
      return false;
  }
}

interface ParseExpressionOptions {
  stopAtComma?: boolean;
  noAs?: boolean;
}

type Gen<T> = Generator<symbol, T, void>;

/**
 * Incremental streaming parser.
 *
 * A single instance owns the lexical state, token queue and suspended
 * recursive-descent generator.  `push()` may be called with arbitrary
 * chunk boundaries; all offsets are absolute UTF-8 byte offsets.
 */
export class GeneratorJqStreamParser {
  private readonly handlers: StreamParserHandlers;
  private readonly lexer: JqLexer;
  private queue: Token[] = [];
  private head = 0;
  private finished = false;
  private closed = false;
  private generator: Gen<void> | null = null;
  private batch: StreamPushResult = emptyBatch();
  private eofToken: Token = {
    type: 'eof',
    value: '',
    start: clonePosition(ZERO_POSITION),
    end: clonePosition(ZERO_POSITION),
  };

  constructor(handlers: StreamParserHandlers = {}) {
    this.handlers = handlers;
    this.lexer = new JqLexer(
      (token) => this.handleLexToken(token),
      (diagnostic) => this.handleDiagnostic(diagnostic),
    );
  }

  /** Feed one arbitrary byte slice and return events produced by this slice. */
  push(chunk: StreamChunk): StreamPushResult {
    if (this.closed) throw new Error('JqStreamParser: cannot push after finish()');
    const batch = this.beginBatch();
    const queuedBefore = this.queue.length;
    this.lexer.feed(chunk);
    if (this.queue.length > queuedBefore) this.pump();
    return batch;
  }

  /** Stream-compatible alias for {@link push}. */
  write(chunk: StreamChunk): StreamPushResult {
    return this.push(chunk);
  }

  /** Flush lexical state, parse the trailing program and return final events. */
  finish(): StreamPushResult {
    if (this.closed) return this.batch;
    this.closed = true;
    this.finished = true;
    const batch = this.beginBatch();
    this.lexer.finish();
    const position = this.lexer.getPosition();
    this.eofToken = {
      type: 'eof',
      value: '',
      start: clonePosition(position),
      end: clonePosition(position),
    };
    this.pump();
    return batch;
  }

  /** Optional final chunk followed by {@link finish}. */
  end(chunk?: StreamChunk): StreamPushResult {
    if (chunk !== undefined) this.push(chunk);
    return this.finish();
  }

  get isFinished(): boolean {
    return this.closed;
  }

  private beginBatch(): StreamPushResult {
    this.batch = emptyBatch();
    return this.batch;
  }

  private handleLexToken(token: Token): void {
    this.batch.tokens.push(token);
    this.handlers.onToken?.(token);
    if (token.type !== 'comment') this.queue.push(token);
  }

  private handleDiagnostic(diagnostic: Diagnostic): void {
    this.batch.diagnostics.push(diagnostic);
    this.handlers.onDiagnostic?.(diagnostic);
  }

  private report(
    code: DiagnosticCode | string,
    message: string,
    start: Position | Token,
    end: Position | Token,
    severity: DiagnosticSeverity = 'error',
  ): Diagnostic {
    const startPosition = 'start' in start ? start.start : start;
    const endPosition = 'end' in end ? end.end : end;
    const diagnostic: Diagnostic = {
      code,
      message,
      severity,
      start: clonePosition(startPosition),
      end: clonePosition(endPosition),
    };
    this.handleDiagnostic(diagnostic);
    return diagnostic;
  }

  private fail(
    code: DiagnosticCode | string,
    message: string,
    start: Position | Token,
    end: Position | Token,
  ): never {
    const diagnostic = this.report(code, message, start, end);
    throw new ParseAbort(diagnostic);
  }

  private node(
    type: string,
    start: Position | Token,
    end: Position | Token,
    properties: Record<string, unknown> = {},
  ): JqNode {
    const startPosition = 'start' in start ? start.start : start;
    const endPosition = 'end' in end ? end.end : end;
    const node: JqNode = {
      type,
      start: clonePosition(startPosition),
      end: clonePosition(endPosition),
      ...properties,
    };
    this.batch.nodes.push(node);
    this.handlers.onNode?.(node);
    return node;
  }

  private pump(): void {
    if (!this.generator) this.generator = this.runPrograms();
    try {
      let result = this.generator.next();
      while (!result.done) {
        if (result.value === WAIT) return;
        result = this.generator.next();
      }
      this.generator = null;
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      const position = this.lexer.getPosition();
      this.report(
        'internal-parser-error',
        `Unexpected parser failure: ${message}`,
        position,
        position,
      );
      this.generator = null;
    }
  }

  private *runPrograms(): Gen<void> {
    for (;;) {
      const first = yield* this.peek();
      if (first.type === 'eof') return;
      const program = yield* this.parseProgram();
      this.batch.programs.push(program);
      this.handlers.onProgram?.(program);
    }
  }

  private *peek(): Gen<Token> {
    while (this.head >= this.queue.length) {
      if (this.finished) return this.eofToken;
      yield WAIT;
    }
    return this.queue[this.head] as Token;
  }

  private *take(): Gen<Token> {
    const token = yield* this.peek();
    if (token.type !== 'eof') {
      this.head += 1;
      if (this.head >= 256 && this.head * 2 >= this.queue.length) {
        this.queue.splice(0, this.head);
        this.head = 0;
      }
    }
    return token;
  }

  private *expectToken(type: TokenType, code: string, message?: string): Gen<Token> {
    const token = yield* this.peek();
    if (token.type !== type) {
      this.fail(
        code,
        message ?? `Expected ${type} but found ${tokenLabel(token)}`,
        token,
        token,
      );
    }
    return yield* this.take();
  }

  private *expectKeyword(value: string, code = 'expected-keyword', message?: string): Gen<Token> {
    const token = yield* this.peek();
    if (token.type !== 'identifier' || token.value !== value) {
      this.fail(
        code,
        message ?? `Expected keyword '${value}' but found ${tokenLabel(token)}`,
        token,
        token,
      );
    }
    return yield* this.take();
  }

  private *parseProgram(): Gen<JqNode> {
    const startToken = yield* this.peek();
    try {
      const expression = yield* this.parseExpression(0);
      const terminator = yield* this.peek();
      if (terminator.type === ';') {
        yield* this.take();
      } else if (terminator.type !== 'eof') {
        this.fail(
          'expected-semicolon',
          `Expected ';' or end of program but found ${tokenLabel(terminator)}`,
          terminator,
          terminator,
        );
      }
      return this.node('program', startToken, expression.end, { expression });
    } catch (error) {
      if (!(error instanceof ParseAbort)) throw error;
      const recoveredEnd = yield* this.recoverToSemicolon();
      return this.node('error-program', startToken, recoveredEnd, {
        message: error.diagnostic.message,
        diagnostic: error.diagnostic,
      });
    }
  }

  private *recoverToSemicolon(): Gen<Position> {
    let bracketDepth = 0;
    let end = this.eofToken.end;
    for (;;) {
      const token = yield* this.peek();
      if (token.type === 'eof') return token.end;
      if (token.type === ';' && bracketDepth === 0) {
        yield* this.take();
        return token.end;
      }
      if (OPEN_BRACKETS.has(token.type)) bracketDepth += 1;
      if (CLOSE_BRACKETS.has(token.type) && bracketDepth > 0) bracketDepth -= 1;
      if (token.type === 'interpolation-start') bracketDepth += 1;
      if (token.type === 'interpolation-end' && bracketDepth > 0) bracketDepth -= 1;
      yield* this.take();
      end = token.end;
    }
  }

  private *parseExpression(
    minimumPrecedence = 0,
    options: ParseExpressionOptions = {},
  ): Gen<JqNode> {
    let left = yield* this.parseUnary();
    for (;;) {
      const token = yield* this.peek();
      if (token.type === 'eof') break;

      if (
        !options.noAs &&
        minimumPrecedence === 0 &&
        token.type === 'identifier' &&
        token.value === 'as'
      ) {
        return yield* this.parseBindingExpression(left);
      }

      if (options.stopAtComma && token.type === ',') break;
      const precedence = infixPrecedence(token);
      if (precedence === null || precedence < minimumPrecedence) break;

      yield* this.take();
      const next = yield* this.peek();
      if (!startsExpression(next)) {
        if (token.type === '|') {
          this.fail(
            'dangling-pipe',
            `Dangling pipe: expected an expression after '|' at line ${token.start.line}, column ${token.start.column}`,
            token.start,
            token.end,
          );
        }
        this.fail(
          'missing-operand',
          `Missing right-hand operand after ${tokenLabel(token)}`,
          token.start,
          token.end,
        );
      }
      const right = yield* this.parseExpression(precedence + 1);
      left = this.node('binary', left.start, right.end, {
        operator: token.value,
        left,
        right,
      });
    }
    return left;
  }

  private *parseBindingExpression(source: JqNode): Gen<JqNode> {
    const asToken = yield* this.take();
    const pattern = yield* this.parseBindingPattern();
    yield* this.expectToken('|', 'expected-pipe', "Expected '|' after an 'as' binding");
    const body = yield* this.parseExpression(0);
    return this.node('binding', source.start, body.end, {
      source,
      pattern,
      asToken: { line: asToken.start.line, column: asToken.start.column, offset: asToken.start.offset },
      body,
    });
  }

  private *parseBindingPattern(): Gen<JqNode> {
    const token = yield* this.peek();
    if (token.type === 'variable') {
      const variable = yield* this.take();
      if (!variable.name) {
        this.fail('invalid-binding', 'Expected a variable name after $ in binding', variable, variable);
      }
      return this.node('binding-pattern', variable.start, variable.end, {
        kind: 'variable',
        name: variable.name,
      });
    }
    if (token.type === '[') {
      const open = yield* this.take();
      const patterns: JqNode[] = [];
      if ((yield* this.peek()).type !== ']') {
        for (;;) {
          patterns.push(yield* this.parseBindingPattern());
          const separator = yield* this.peek();
          if (separator.type === ',') {
            yield* this.take();
            continue;
          }
          if (separator.type === ']') break;
          this.fail('invalid-binding', 'Expected , or ] in array binding pattern', separator, separator);
        }
      }
      const close = yield* this.expectToken(']', 'invalid-binding', 'Unclosed array binding pattern');
      return this.node('binding-pattern', open.start, close.end, { kind: 'array', patterns });
    }
    if (token.type === '{') {
      const open = yield* this.take();
      const entries: Array<{ key: JqNode; pattern: JqNode }> = [];
      if ((yield* this.peek()).type !== '}') {
        for (;;) {
          const keyToken = yield* this.peek();
          let key: JqNode;
          if (keyToken.type === 'identifier') {
            const keyTokenConsumed = yield* this.take();
            key = this.node('literal', keyTokenConsumed, keyTokenConsumed, {
              kind: 'string',
              value: keyTokenConsumed.value,
            });
          } else if (keyToken.type === 'string-start') {
            key = yield* this.parseStringLiteral();
          } else {
            this.fail('invalid-binding', 'Expected property name in object binding pattern', keyToken, keyToken);
          }
          yield* this.expectToken(':', 'expected-colon', "Expected ':' in object binding pattern");
          const pattern = yield* this.parseBindingPattern();
          entries.push({ key, pattern });
          const separator = yield* this.peek();
          if (separator.type === ',') {
            yield* this.take();
            continue;
          }
          if (separator.type === '}') break;
          this.fail('invalid-binding', 'Expected , or } in object binding pattern', separator, separator);
        }
      }
      const close = yield* this.expectToken('}', 'invalid-binding', 'Unclosed object binding pattern');
      return this.node('binding-pattern', open.start, close.end, { kind: 'object', entries });
    }
    this.fail(
      'invalid-binding',
      `Expected a $variable binding or binding pattern but found ${tokenLabel(token)}`,
      token,
      token,
    );
  }

  private *parseUnary(): Gen<JqNode> {
    const token = yield* this.peek();
    if (token.type === 'identifier') {
      switch (token.value) {
        case 'not': {
          const operator = yield* this.take();
          const argument = yield* this.parseUnary();
          return this.node('unary', operator.start, argument.end, {
            operator: 'not',
            argument,
          });
        }
        case 'def':
          return yield* this.parseDef();
        case 'if':
          return yield* this.parseIf();
        case 'try':
          return yield* this.parseTry();
        case 'reduce':
          return yield* this.parseReduce(false);
        case 'foreach':
          return yield* this.parseReduce(true);
        case 'label':
          return yield* this.parseLabel();
        case 'break':
          return yield* this.parseBreak();
        default:
          break;
      }
    }
    if (token.type === '-' || token.type === '+') {
      const operator = yield* this.take();
      const argument = yield* this.parseUnary();
      return this.node('unary', operator.start, argument.end, {
        operator: operator.value,
        argument,
      });
    }
    return yield* this.parsePostfix();
  }

  private *parsePostfix(): Gen<JqNode> {
    let expression = yield* this.parseAtom();
    for (;;) {
      const token = yield* this.peek();
      if (token.type === '?') {
        const question = yield* this.take();
        expression = this.node('optional', expression.start, question.end, { expression });
        continue;
      }
      if (token.type === '.') {
        const dot = yield* this.take();
        const next = yield* this.peek();
        if (next.type === 'identifier') {
          const name = yield* this.take();
          expression = this.node('field', expression.start, name.end, {
            name: name.value,
            object: expression.type === 'identity' && expression.end.offset === expression.start.offset
              ? null
              : expression,
          });
          continue;
        }
        this.fail('unexpected-token', `Expected a field name after '.' but found ${tokenLabel(next)}`, dot, dot.end);
      }
      if (token.type === '[') {
        expression = yield* this.parseIndex(expression);
        continue;
      }
      if (token.type === '(') {
        expression = yield* this.parseCall(expression);
        continue;
      }
      break;
    }
    return expression;
  }

  private *parseAtom(): Gen<JqNode> {
    const token = yield* this.peek();
    switch (token.type) {
      case 'identifier': {
        const consumed = yield* this.take();
        if (consumed.value === 'null') {
          return this.node('literal', consumed, consumed, { kind: 'null', value: null, raw: consumed.value });
        }
        if (consumed.value === 'true' || consumed.value === 'false') {
          return this.node('literal', consumed, consumed, {
            kind: 'boolean',
            value: consumed.value === 'true',
            raw: consumed.value,
          });
        }
        return this.node('identifier', consumed, consumed, { name: consumed.value });
      }
      case 'variable': {
        const consumed = yield* this.take();
        if (!consumed.name) {
          this.fail('invalid-variable', 'Expected a variable name after $', consumed, consumed.end);
        }
        return this.node('variable', consumed, consumed, { name: consumed.name });
      }
      case 'format': {
        const consumed = yield* this.take();
        if (!consumed.name) {
          this.fail('invalid-format', 'Expected a format name after @', consumed, consumed.end);
        }
        const next = yield* this.peek();
        if (next.type === 'string-start') {
          const string = yield* this.parseStringLiteral();
          return this.node('formatted-string', consumed.start, string.end, {
            format: consumed.name,
            string,
          });
        }
        return this.node('format', consumed, consumed, { name: consumed.name });
      }
      case 'number': {
        const consumed = yield* this.take();
        const value = Number(consumed.value);
        if (!Number.isFinite(value)) {
          this.report('invalid-number', `Invalid numeric literal ${consumed.value}`, consumed, consumed);
        }
        return this.node('literal', consumed, consumed, {
          kind: 'number',
          value: Number.isFinite(value) ? value : null,
          raw: consumed.value,
        });
      }
      case 'string-start':
        return yield* this.parseStringLiteral();
      case '(': {
        const open = yield* this.take();
        const afterOpen = yield* this.peek();
        if (afterOpen.type === ')') {
          const close = yield* this.take();
          this.fail('unexpected-token', 'Empty parentheses are not a valid expression', open, close);
        }
        const expression = yield* this.parseExpression(0);
        const close = yield* this.expectToken(')', 'unexpected-token', 'Unclosed parenthesized expression');
        return this.node('group', open.start, close.end, { expression });
      }
      case '{':
        return yield* this.parseObject();
      case '[':
        return yield* this.parseArray();
      case '.': {
        const dot = yield* this.take();
        const next = yield* this.peek();
        if (next.type === 'identifier') {
          const name = yield* this.take();
          return this.node('field', dot.start, name.end, { name: name.value, object: null });
        }
        return this.node('identity', dot, dot, {});
      }
      case '..': {
        const consumed = yield* this.take();
        return this.node('recurse', consumed, consumed, {});
      }
      case 'eof':
        this.fail('unexpected-token', 'Unexpected end of input', token, token);
      default:
        this.fail(
          'unexpected-token',
          `Unexpected ${tokenLabel(token)}`,
          token,
          token,
        );
    }
  }

  private *parseStringLiteral(): Gen<JqNode> {
    const open = yield* this.expectToken('string-start', 'unterminated-string', 'Expected opening double quote');
    const parts: JqNode[] = [];
    let staticValue = '';
    let interpolated = false;

    for (;;) {
      const token = yield* this.peek();
      if (token.type === 'string-text') {
        const text = yield* this.take();
        staticValue += text.value;
        parts.push(this.node('string-text-part', text, text, { value: text.value }));
        continue;
      }
      if (token.type === 'string-escape') {
        const escape = yield* this.take();
        const decoded = escape.decoded ?? escape.value;
        staticValue += decoded;
        parts.push(this.node('string-escape-part', escape, escape, {
          raw: escape.value,
          decoded,
        }));
        continue;
      }
      if (token.type === 'interpolation-start') {
        const start = yield* this.take();
        const expression = yield* this.parseExpression(0);
        const close = yield* this.peek();
        if (close.type !== 'interpolation-end') {
          this.fail(
            'unclosed-interpolation',
            `Unclosed interpolation '\\(' opened at line ${start.start.line}, column ${start.start.column}`,
            start.start,
            close.end,
          );
        }
        const end = yield* this.take();
        interpolated = true;
        parts.push(this.node('interpolation-part', start.start, end.end, { expression }));
        continue;
      }
      if (token.type === 'string-end') {
        const end = yield* this.take();
        return this.node('string', open.start, end.end, {
          parts,
          value: interpolated ? null : staticValue,
          staticValue,
          interpolated,
        });
      }
      if (token.type === 'eof') {
        this.fail(
          'unterminated-string',
          `Unterminated double-quoted string opened at line ${open.start.line}, column ${open.start.column}`,
          open.start,
          this.eofToken.end,
        );
      }
      this.fail('unexpected-token', `Unexpected ${tokenLabel(token)} inside string`, token, token);
    }
  }

  private *parseIndex(object: JqNode): Gen<JqNode> {
    const open = yield* this.expectToken('[', 'unclosed-bracket', 'Expected [ for index');
    const first = yield* this.peek();
    if (first.type === ']') {
      const close = yield* this.take();
      return this.node('index', object.start, close.end, { object, index: null });
    }
    if (first.type === ':') {
      yield* this.take();
      let end: JqNode | null = null;
      if ((yield* this.peek()).type !== ']') end = yield* this.parseExpression(0);
      const close = yield* this.expectToken(']', 'unclosed-bracket', 'Unclosed slice bracket');
      return this.node('slice', object.start, close.end, { object, start: null, end });
    }
    const index = yield* this.parseExpression(0);
    const separator = yield* this.peek();
    if (separator.type === ':') {
      yield* this.take();
      let end: JqNode | null = null;
      if ((yield* this.peek()).type !== ']') end = yield* this.parseExpression(0);
      const close = yield* this.expectToken(']', 'unclosed-bracket', 'Unclosed slice bracket');
      return this.node('slice', object.start, close.end, { object, start: index, end });
    }
    const close = yield* this.expectToken(']', 'unclosed-bracket', 'Unclosed index bracket');
    return this.node('index', object.start, close.end, { object, index });
  }

  private *parseCall(callee: JqNode): Gen<JqNode> {
    const open = yield* this.take();
    const args: JqNode[] = [];
    if ((yield* this.peek()).type !== ')') {
      args.push(yield* this.parseExpression(0));
      while ((yield* this.peek()).type === ';') {
        yield* this.take();
        if ((yield* this.peek()).type === ')') break;
        args.push(yield* this.parseExpression(0));
      }
    }
    const close = yield* this.expectToken(')', 'unclosed-bracket', 'Unclosed function call');
    return this.node('call', callee.start, close.end, { callee, args });
  }

  private *parseObject(): Gen<JqNode> {
    const open = yield* this.expectToken('{', 'unclosed-bracket', 'Expected { for object construction');
    const entries: Array<Record<string, unknown>> = [];
    if ((yield* this.peek()).type === '}') {
      const close = yield* this.take();
      return this.node('object', open.start, close.end, { entries });
    }
    for (;;) {
      const keyToken = yield* this.peek();
      let key: JqNode;
      let shorthand = false;
      if (keyToken.type === 'identifier') {
        const keyTokenConsumed = yield* this.take();
        key = this.node('literal', keyTokenConsumed, keyTokenConsumed, {
          kind: 'string',
          value: keyTokenConsumed.value,
        });
        const afterKey = yield* this.peek();
        if (afterKey.type === ':') {
          yield* this.take();
          const value = yield* this.parseExpression(0, { stopAtComma: true });
          entries.push({ key, value, shorthand: false });
        } else if (afterKey.type === ',' || afterKey.type === '}') {
          const value = this.node('field', keyTokenConsumed.start, keyTokenConsumed.end, {
            name: keyTokenConsumed.value,
            object: null,
          });
          entries.push({ key, value, shorthand: true });
          shorthand = true;
        } else {
          this.fail(
            'expected-colon',
            `Expected ':' after object key ${keyTokenConsumed.value} but found ${tokenLabel(afterKey)}`,
            afterKey,
            afterKey,
          );
        }
      } else if (keyToken.type === 'string-start') {
        key = yield* this.parseStringLiteral();
        yield* this.expectToken(':', 'expected-colon', "Expected ':' after object key");
        const value = yield* this.parseExpression(0, { stopAtComma: true });
        entries.push({ key, value, shorthand: false });
      } else if (keyToken.type === '(') {
        key = yield* this.parseAtom();
        yield* this.expectToken(':', 'expected-colon', "Expected ':' after dynamic object key");
        const value = yield* this.parseExpression(0, { stopAtComma: true });
        entries.push({ key, value, shorthand: false });
      } else {
        this.fail(
          'invalid-object-key',
          `Expected object key identifier, string or (expression), found ${tokenLabel(keyToken)}`,
          keyToken,
          keyToken,
        );
      }

      const separator = yield* this.peek();
      if (separator.type === ',') {
        yield* this.take();
        if ((yield* this.peek()).type === '}') {
          const close = yield* this.take();
          return this.node('object', open.start, close.end, { entries });
        }
        continue;
      }
      if (separator.type === '}') {
        const close = yield* this.take();
        return this.node('object', open.start, close.end, { entries });
      }
      this.fail(
        'expected-object-separator',
        `Expected ',' or '}' between object entries but found ${tokenLabel(separator)}`,
        separator,
        separator,
      );
    }
  }

  private *parseArray(): Gen<JqNode> {
    const open = yield* this.expectToken('[', 'unclosed-bracket', 'Expected [ for array construction');
    const elements: JqNode[] = [];
    if ((yield* this.peek()).type === ']') {
      const close = yield* this.take();
      return this.node('array', open.start, close.end, { elements });
    }
    for (;;) {
      elements.push(yield* this.parseExpression(0, { stopAtComma: true }));
      const separator = yield* this.peek();
      if (separator.type === ',') {
        yield* this.take();
        if ((yield* this.peek()).type === ']') {
          const close = yield* this.take();
          return this.node('array', open.start, close.end, { elements });
        }
        continue;
      }
      if (separator.type === ']') {
        const close = yield* this.take();
        return this.node('array', open.start, close.end, { elements });
      }
      this.fail(
        'expected-array-separator',
        `Expected ',' or ']' between array elements but found ${tokenLabel(separator)}`,
        separator,
        separator,
      );
    }
  }

  private *parseIf(): Gen<JqNode> {
    const start = yield* this.expectKeyword('if');
    const branches: Array<{ condition: JqNode; body: JqNode }> = [];
    let condition = yield* this.parseExpression(0);
    yield* this.expectKeyword('then', 'expected-keyword', "Expected 'then' after if condition");
    let body = yield* this.parseExpression(0);
    branches.push({ condition, body });
    for (;;) {
      const token = yield* this.peek();
      if (token.type !== 'identifier' || token.value !== 'elif') break;
      yield* this.take();
      condition = yield* this.parseExpression(0);
      yield* this.expectKeyword('then', 'expected-keyword', "Expected 'then' after elif condition");
      body = yield* this.parseExpression(0);
      branches.push({ condition, body });
    }
    let alternate: JqNode | null = null;
    const elseToken = yield* this.peek();
    if (elseToken.type === 'identifier' && elseToken.value === 'else') {
      yield* this.take();
      alternate = yield* this.parseExpression(0);
    }
    const end = yield* this.expectKeyword('end', 'expected-keyword', "Expected 'end' to close if expression");
    return this.node('if', start.start, end.end, { branches, alternate });
  }

  private *parseTry(): Gen<JqNode> {
    const start = yield* this.expectKeyword('try');
    const expression = yield* this.parseExpression(0);
    let catchExpression: JqNode | null = null;
    const token = yield* this.peek();
    if (token.type === 'identifier' && token.value === 'catch') {
      yield* this.take();
      catchExpression = yield* this.parseExpression(0);
    }
    return this.node('try', start.start, catchExpression ? catchExpression.end : expression.end, {
      expression,
      catch: catchExpression,
    });
  }

  private *parseReduce(foreach: boolean): Gen<JqNode> {
    const keyword = foreach ? 'foreach' : 'reduce';
    const start = yield* this.expectKeyword(keyword);
    const source = yield* this.parseExpression(0, { noAs: true });
    yield* this.expectKeyword('as', 'invalid-binding', `Expected 'as' after ${keyword} source`);
    const pattern = yield* this.parseBindingPattern();
    const open = yield* this.expectToken('(', 'unclosed-bracket', `Expected '(' after ${keyword} binding`);
    const initial = yield* this.parseExpression(0);
    yield* this.expectToken(';', 'expected-semicolon', `Expected ';' after ${keyword} initial value`);
    const update = yield* this.parseExpression(0);
    let extract: JqNode | null = null;
    if (foreach) {
      yield* this.expectToken(';', 'expected-semicolon', "Expected ';' after foreach update");
      extract = yield* this.parseExpression(0);
    }
    const close = yield* this.expectToken(')', 'unclosed-bracket', `Unclosed ${keyword} parentheses`);
    const variableName =
      pattern.type === 'binding-pattern' && pattern.kind === 'variable'
        ? (pattern.name as string)
        : null;
    return this.node(foreach ? 'foreach' : 'reduce', start.start, close.end, {
      source,
      pattern,
      variable: variableName,
      initial,
      update,
      extract,
    });
  }

  private *parseDef(): Gen<JqNode> {
    const start = yield* this.expectKeyword('def');
    const nameToken = yield* this.peek();
    if (nameToken.type !== 'identifier') {
      this.fail('expected-def-name', `Expected function name after def but found ${tokenLabel(nameToken)}`, nameToken, nameToken);
    }
    const name = yield* this.take();
    const params: Array<{ kind: 'filter' | 'variable'; name: string; loc: Span }> = [];
    if ((yield* this.peek()).type === '(') {
      yield* this.take();
      if ((yield* this.peek()).type !== ')') {
        for (;;) {
          const parameter = yield* this.peek();
          if (parameter.type === 'variable') {
            const consumed = yield* this.take();
            if (!consumed.name) this.fail('invalid-formal', 'Expected variable parameter name', consumed, consumed.end);
            params.push({ kind: 'variable', name: consumed.name, loc: { start: consumed.start, end: consumed.end } });
          } else if (parameter.type === 'identifier') {
            const consumed = yield* this.take();
            params.push({ kind: 'filter', name: consumed.value, loc: { start: consumed.start, end: consumed.end } });
          } else {
            this.fail('invalid-formal', `Expected function or variable parameter but found ${tokenLabel(parameter)}`, parameter, parameter);
          }
          const separator = yield* this.peek();
          if (separator.type === ';') {
            yield* this.take();
            continue;
          }
          if (separator.type === ')') break;
          this.fail('invalid-formal', "Expected ';' or ')' between def parameters", separator, separator);
        }
      }
      yield* this.expectToken(')', 'invalid-formal', 'Unclosed def parameter list');
    }
    yield* this.expectToken(':', 'expected-colon', "Expected ':' after def name and parameters");
    const body = yield* this.parseExpression(0);
    const separator = yield* this.expectToken(';', 'expected-semicolon', "Expected ';' after def body");
    let continuation: JqNode | null = null;
    const after = yield* this.peek();
    if (after.type !== 'eof' && after.type !== ';') {
      continuation = yield* this.parseExpression(0);
    }
    return this.node('def', start.start, continuation ? continuation.end : separator.end, {
      name: name.value,
      params,
      body,
      continuation,
    });
  }

  private *parseLabel(): Gen<JqNode> {
    const start = yield* this.expectKeyword('label');
    const name = yield* this.expectToken('variable', 'invalid-binding', 'Expected label variable');
    yield* this.expectToken('|', 'expected-pipe', "Expected '|' after label name");
    const body = yield* this.parseExpression(0);
    return this.node('label', start.start, body.end, { name: name.name ?? name.value, body });
  }

  private *parseBreak(): Gen<JqNode> {
    const start = yield* this.expectKeyword('break');
    const name = yield* this.expectToken('variable', 'invalid-binding', 'Expected break label variable');
    return this.node('break', start.start, name.end, { name: name.name ?? name.value });
  }
}

/** Parse a complete in-memory input and collect every streaming event. */
export function parseJqGenerator(
  input: Uint8Array | string | ArrayBuffer | ArrayLike<number>,
  handlers: StreamParserHandlers = {},
): ParseJqResult {
  const bytes =
    typeof input === 'string'
      ? new TextEncoder().encode(input)
      : input instanceof ArrayBuffer
        ? new Uint8Array(input)
        : normalizeChunk(input);
  const tokens: Token[] = [];
  const nodes: JqNode[] = [];
  const programs: JqNode[] = [];
  const diagnostics: Diagnostic[] = [];
  const parser = new GeneratorJqStreamParser({
    onToken: (token) => {
      tokens.push(token);
      handlers.onToken?.(token);
    },
    onNode: (node) => {
      nodes.push(node);
      handlers.onNode?.(node);
    },
    onProgram: (program) => {
      programs.push(program);
      handlers.onProgram?.(program);
    },
    onDiagnostic: (diagnostic) => {
      diagnostics.push(diagnostic);
      handlers.onDiagnostic?.(diagnostic);
    },
  });
  parser.push(bytes);
  parser.finish();
  diagnostics.sort(compareDiagnostics);
  return { tokens, nodes, programs, ast: programs, diagnostics };
}

/** Parse a sequence of chunks with one persistent streaming parser. */
export function parseJqChunksGenerator(
  chunks: ReadonlyArray<StreamChunk>,
  handlers: StreamParserHandlers = {},
): ParseJqResult {
  const tokens: Token[] = [];
  const nodes: JqNode[] = [];
  const programs: JqNode[] = [];
  const diagnostics: Diagnostic[] = [];
  const parser = new GeneratorJqStreamParser({
    onToken: (token) => {
      tokens.push(token);
      handlers.onToken?.(token);
    },
    onNode: (node) => {
      nodes.push(node);
      handlers.onNode?.(node);
    },
    onProgram: (program) => {
      programs.push(program);
      handlers.onProgram?.(program);
    },
    onDiagnostic: (diagnostic) => {
      diagnostics.push(diagnostic);
      handlers.onDiagnostic?.(diagnostic);
    },
  });
  for (const chunk of chunks) parser.push(chunk);
  parser.finish();
  diagnostics.sort(compareDiagnostics);
  return { tokens, nodes, programs, ast: programs, diagnostics };
}

/** Convenience factory for the persistent generator-based reference engine. */
export function createGeneratorJqStreamParser(
  handlers: StreamParserHandlers = {},
): GeneratorJqStreamParser {
  return new GeneratorJqStreamParser(handlers);
}

export {
  FastJqStreamParser as JqStreamParser,
  parseJqFast as parseJq,
  parseJqFastChunks as parseJqChunks,
} from './jq-fast-stream.ts';
export { FastJqParser, IncompleteInput } from './jq-fast-parser.ts';
