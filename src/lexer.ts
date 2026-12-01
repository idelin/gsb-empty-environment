/**
 * Zero-dependency lightweight JavaScript lexer.
 *
 * Produces a flat token stream with exact 1-based line/column positions.
 * Template literals are tokenized as a single structured token: cooked
 * literal chunks plus raw substitution slices (the parser re-parses each
 * substitution with a position-mapped sub-parser).
 *
 * Malformed input (unterminated strings/templates/comments, invalid Unicode
 * escapes, bracket nesting beyond the safety cap) throws {@link LexError} so
 * the engine can fail closed.
 */

import type { SourcePos, Span } from './ast.ts';

export const MAX_BRACKET_DEPTH = 512;

export class LexError extends Error {
  readonly pos: SourcePos;
  constructor(message: string, pos: SourcePos) {
    super(message);
    this.name = 'LexError';
    this.pos = pos;
  }
}

export interface TemplateSubSlice {
  /** Raw source text inside `${ ... }`, excluding the braces. */
  source: string;
  /** Position of the first character of the slice. */
  start: SourcePos;
  /** Position immediately after the matching closing `}`. */
  end: SourcePos;
}

export interface TemplateData {
  /** Cooked literal chunks (escape sequences decoded). */
  quasis: string[];
  /** Raw substitution slices, aligned with the gaps between quasis. */
  substitutions: TemplateSubSlice[];
}

export interface RegexTokenValue {
  pattern: string;
  flags: string;
}

export type TokenKind =
  | 'ident'
  | 'number'
  | 'string'
  | 'template'
  | 'regex'
  | 'punct'
  | 'eof';

export type TokenValue =
  | string
  | number
  | boolean
  | null
  | TemplateData
  | RegexTokenValue;

export interface Token {
  kind: TokenKind;
  /** Raw source text of the token. */
  text: string;
  /** Decoded/cooked value for literals and structured template data. */
  value: TokenValue;
  start: SourcePos;
  end: SourcePos;
}

const PUNCTUATORS_3 = ['>>>=', '===', '!==', '>>>', '...', '&&=', '||=', '??='];
const PUNCTUATORS_2 = [
  '>>=', '<<=', '**=',
  '=>', '==', '!=', '<=', '>=', '++', '--', '+=', '-=', '*=', '/=',
  '%=', '&=', '|=', '^=', '**', '<<', '>>', '&&', '||', '??', '?.',
];
const PUNCTUATORS_1 = new Set([
  '{', '}', '(', ')', '[', ']', '.', ';', ',', '<', '>', '+', '-',
  '*', '%', '&', '|', '^', '!', '~', '?', ':', '=', '/',
]);

const KEYWORD_EXPECTS_EXPRESSION = new Set([
  'return', 'typeof', 'instanceof', 'in', 'of', 'new', 'delete', 'void',
  'throw', 'else', 'do', 'case', 'yield', 'await', 'extends',
]);

function isIdentifierStart(ch: string | undefined): boolean {
  if (ch === undefined) return false;
  return ch === '_' || ch === '$' || (ch >= 'a' && ch <= 'z') ||
    (ch >= 'A' && ch <= 'Z') || ch.charCodeAt(0) > 0x7f;
}

function isIdentifierPart(ch: string | undefined): boolean {
  if (ch === undefined) return false;
  return isIdentifierStart(ch) || (ch >= '0' && ch <= '9');
}

function isDigit(ch: string | undefined): boolean {
  return ch !== undefined && ch >= '0' && ch <= '9';
}

/** Build offsets where each line starts (offset of the first char of line). */
export function buildLineStarts(source: string): number[] {
  const starts = [0];
  for (let i = 0; i < source.length; i += 1) {
    const ch = source[i];
    if (ch === '\n') starts.push(i + 1);
    else if (ch === '\r') {
      starts.push(i + 1 + (source[i + 1] === '\n' ? 1 : 0));
      if (source[i + 1] === '\n') i += 1;
    }
  }
  return starts;
}

/** Convert a zero-based offset to a 1-based line/column position. */
export function positionAt(lineStarts: number[], offset: number): SourcePos {
  let lo = 0;
  let hi = lineStarts.length - 1;
  while (lo < hi) {
    const mid = (lo + hi + 1) >> 1;
    if (lineStarts[mid] <= offset) lo = mid;
    else hi = mid - 1;
  }
  const lineStart = lineStarts[lo];
  return { offset, line: lo + 1, column: offset - lineStart + 1 };
}

export class Lexer {
  private readonly src: string;
  private readonly lineStarts: number[];
  private i = 0;
  private line = 1;
  private column = 1;
  private bracketDepth = 0;
  private prev: Token | null = null;

  constructor(source: string) {
    this.src = source;
    this.lineStarts = buildLineStarts(source);
  }

  /** Current position of index `i`. */
  private pos(): SourcePos {
    return { offset: this.i, line: this.line, column: this.column };
  }

  private peek(offset = 0): string | undefined {
    return this.src[this.i + offset];
  }

  /** Advance one code unit, keeping line/column accounting in sync. */
  private advance(): string {
    const ch = this.src[this.i];
    this.i += 1;
    if (ch === '\n') {
      this.line += 1;
      this.column = 1;
    } else if (ch === '\r') {
      if (this.src[this.i] === '\n') {
        this.i += 1;
      }
      this.line += 1;
      this.column = 1;
    } else {
      this.column += 1;
    }
    return ch;
  }

  /** Position for an arbitrary offset using the precomputed line index. */
  private posAtOffset(offset: number): SourcePos {
    return positionAt(this.lineStarts, offset);
  }

  tokenize(): Token[] {
    const tokens: Token[] = [];
    for (;;) {
      this.skipTrivia();
      const start = this.pos();
      if (this.i >= this.src.length) {
        const eof: Token = {
          kind: 'eof', text: '', value: null, start, end: start,
        };
        tokens.push(eof);
        return tokens;
      }
      const token = this.readToken(start);
      tokens.push(token);
      this.prev = token;
    }
  }

  private skipTrivia(): void {
    for (;;) {
      const ch = this.peek();
      if (ch === undefined) return;
      if (ch === ' ' || ch === '\t' || ch === '\n' || ch === '\r' ||
          ch === '\f' || ch === '\v' || ch === '\u00a0' ||
          ch === '\uFEFF') {
        this.advance();
        continue;
      }
      if (ch === '/' && this.peek(1) === '/') {
        this.advance();
        this.advance();
        while (this.peek() !== undefined && this.peek() !== '\n' &&
               this.peek() !== '\r') {
          this.advance();
        }
        continue;
      }
      if (ch === '/' && this.peek(1) === '*') {
        this.advance();
        this.advance();
        let closed = false;
        while (this.peek() !== undefined) {
          if (this.peek() === '*' && this.peek(1) === '/') {
            this.advance();
            this.advance();
            closed = true;
            break;
          }
          this.advance();
        }
        if (!closed) {
          throw new LexError('未闭合的块注释 /* ... */', this.pos());
        }
        continue;
      }
      return;
    }
  }

  private readToken(start: SourcePos): Token {
    const ch = this.peek() as string;

    if (isIdentifierStart(ch)) return this.readIdentifier(start);
    if (isDigit(ch) || (ch === '.' && isDigit(this.peek(1)))) {
      return this.readNumber(start);
    }
    if (ch === '\'' || ch === '"') return this.readString(start, ch);
    if (ch === '`') return this.readTemplate(start);
    if (ch === '/') return this.readSlash(start);

    return this.readPunctuator(start);
  }

  private readIdentifier(start: SourcePos): Token {
    let text = '';
    while (isIdentifierPart(this.peek())) {
      text += this.advance();
    }
    return { kind: 'ident', text, value: text, start, end: this.pos() };
  }

  private readNumber(start: SourcePos): Token {
    let text = '';
    const first = this.peek();
    if (first === '0' && (this.peek(1) === 'x' || this.peek(1) === 'X')) {
      text += this.advance();
      text += this.advance();
      while (/[0-9a-fA-F_]/.test(this.peek() ?? '')) text += this.advance();
    } else if (first === '0' && (this.peek(1) === 'b' || this.peek(1) === 'B')) {
      text += this.advance();
      text += this.advance();
      while (/[01_]/.test(this.peek() ?? '')) text += this.advance();
    } else if (first === '0' && (this.peek(1) === 'o' || this.peek(1) === 'O')) {
      text += this.advance();
      text += this.advance();
      while (/[0-7_]/.test(this.peek() ?? '')) text += this.advance();
    } else {
      while (isDigit(this.peek()) || this.peek() === '_') {
        text += this.advance();
      }
      if (this.peek() === '.' && this.peek(1) !== '.') {
        text += this.advance();
        while (isDigit(this.peek()) || this.peek() === '_') {
          text += this.advance();
        }
      } else if (this.peek() === '.' && this.peek(1) === '.') {
        // `1..toString`: consume the first dot as part of the numeric token.
        text += this.advance();
      }
      if (this.peek() === 'e' || this.peek() === 'E') {
        let look = this.i + 1;
        if (this.src[look] === '+' || this.src[look] === '-') look += 1;
        if (isDigit(this.src[look])) {
          text += this.advance(); // e/E
          if (this.peek() === '+' || this.peek() === '-') text += this.advance();
          while (isDigit(this.peek()) || this.peek() === '_') {
            text += this.advance();
          }
        }
      }
    }
    if (this.peek() === 'n') text += this.advance();
    const normalized = text.replace(/_/g, '');
    let value: number | null = Number(normalized);
    if (!Number.isFinite(value)) value = null;
    return {
      kind: 'number', text, value: value ?? null, start, end: this.pos(),
    };
  }

  /**
   * Consume an escape sequence whose leading backslash is the current char.
   * Returns the cooked character(s).
   */
  private consumeEscape(): string {
    const backslash = this.advance();
    if (backslash !== '\\') throw new LexError('内部错误：期望转义反斜杠', this.pos());
    const ch = this.peek();
    if (ch === undefined) {
      throw new LexError('字符串转义序列未闭合', this.pos());
    }
    this.advance(); // consume escape introducer
    switch (ch) {
      case 'n': return '\n';
      case 'r': return '\r';
      case 't': return '\t';
      case 'b': return '\b';
      case 'f': return '\f';
      case 'v': return '\v';
      case '0': return '\0';
      case 'x': return this.readHexEscape(2);
      case 'u': return this.readUnicodeEscape();
      case '\n':
      case '\r':
        return ''; // line continuation
      default:
        return ch; // identity escape (e.g. `\'`, `\"`, `\_`)
    }
  }

  private readHexEscape(digits: number): string {
    let hex = '';
    for (let d = 0; d < digits; d += 1) {
      const c = this.peek();
      if (c === undefined || !/[0-9a-fA-F]/.test(c)) {
        throw new LexError('无效的 \\x 十六进制转义序列', this.pos());
      }
      hex += this.advance();
    }
    return String.fromCharCode(parseInt(hex, 16));
  }

  private readUnicodeEscape(): string {
    if (this.peek() === '{') {
      this.advance();
      let hex = '';
      while (this.peek() !== '}' && this.peek() !== undefined) {
        const c = this.peek();
        if (!/[0-9a-fA-F]/.test(c ?? '')) {
          throw new LexError('无效的 \\u{...} Unicode 转义序列', this.pos());
        }
        hex += this.advance();
        if (hex.length > 6) {
          throw new LexError('Unicode 转义码点超出范围', this.pos());
        }
      }
      if (this.peek() !== '}' || hex.length === 0) {
        throw new LexError('\\u{...} 转义序列未闭合', this.pos());
      }
      this.advance();
      return String.fromCodePoint(parseInt(hex, 16));
    }
    let hex = '';
    for (let d = 0; d < 4; d += 1) {
      const c = this.peek();
      if (c === undefined || !/[0-9a-fA-F]/.test(c)) {
        throw new LexError('无效的 \\uXXXX Unicode 转义序列', this.pos());
      }
      hex += this.advance();
    }
    return String.fromCharCode(parseInt(hex, 16));
  }

  private readString(start: SourcePos, quote: string): Token {
    this.advance(); // opening quote
    let cooked = '';
    for (;;) {
      const ch = this.peek();
      if (ch === undefined) {
        throw new LexError('字符串字面量未闭合（缺少结束引号）', start);
      }
      if (ch === quote) {
        this.advance();
        return {
          kind: 'string', text: this.src.slice(start.offset, this.i),
          value: cooked, start, end: this.pos(),
        };
      }
      if (ch === '\n' || ch === '\r') {
        throw new LexError('字符串字面量中存在未转义的换行', start);
      }
      if (ch === '\\') {
        cooked += this.consumeEscape();
        continue;
      }
      cooked += this.advance();
    }
  }

  /**
   * Scan a complete template literal starting at the opening backtick
   * (current char is the backtick). Returns the structured token.
   */
  private readTemplate(start: SourcePos): Token {
    this.advance(); // opening backtick
    const quasis: string[] = [];
    const substitutions: TemplateSubSlice[] = [];
    let chunk = '';

    for (;;) {
      const ch = this.peek();
      if (ch === undefined) {
        throw new LexError('模板字符串未闭合（缺少结束反引号）', start);
      }
      if (ch === '`') {
        this.advance();
        quasis.push(chunk);
        const data: TemplateData = { quasis, substitutions };
        return {
          kind: 'template', text: this.src.slice(start.offset, this.i),
          value: data, start, end: this.pos(),
        };
      }
      if (ch === '$' && this.peek(1) === '{') {
        quasis.push(chunk);
        chunk = '';
        this.advance(); // $
        this.advance(); // {
        const subStart = this.pos();
        const closeOffset = this.scanTemplateSubstitution();
        const subEnd = this.posAtOffset(closeOffset + 1);
        substitutions.push({
          source: this.src.slice(subStart.offset, closeOffset),
          start: subStart,
          end: subEnd,
        });
        // scanTemplateSubstitution leaves i at the closing `}`; consume it.
        if (this.peek() === '}') this.advance();
        continue;
      }
      if (ch === '\\') {
        chunk += this.consumeEscape();
        continue;
      }
      chunk += this.advance();
    }
  }

  /**
   * Scan the body of a template `${ ... }` substitution and return the offset
   * of the matching closing `}`. Handles nested strings, templates, comments
   * and regex literals so braces inside them do not unbalance the scan.
   * On entry the opening `{` has already been consumed.
   */
  private scanTemplateSubstitution(): number {
    let braceDepth = 1;
    let lastSignificant = '';
    while (this.peek() !== undefined) {
      const ch = this.peek() as string;
      if (ch === '/' && this.peek(1) === '/') {
        while (this.peek() !== undefined && this.peek() !== '\n' &&
               this.peek() !== '\r') this.advance();
        continue;
      }
      if (ch === '/' && this.peek(1) === '*') {
        this.advance(); this.advance();
        while (this.peek() !== undefined &&
               !(this.peek() === '*' && this.peek(1) === '/')) {
          this.advance();
        }
        if (this.peek() === '*') { this.advance(); this.advance(); }
        continue;
      }
      if (ch === '\'' || ch === '"') {
        this.scanQuotedStringRaw(ch);
        lastSignificant = ch;
        continue;
      }
      if (ch === '`') {
        this.skipNestedTemplate();
        lastSignificant = '`';
        continue;
      }
      if (ch === '/') {
        if (this.regexAllowedAfter(lastSignificant)) {
          this.scanRegexRaw();
          lastSignificant = '/';
          continue;
        }
        this.advance();
        lastSignificant = '/';
        continue;
      }
      if (ch === '{') {
        braceDepth += 1;
        this.checkBracketDepth(braceDepth);
        this.advance();
        lastSignificant = ch;
        continue;
      }
      if (ch === '}') {
        braceDepth -= 1;
        if (braceDepth === 0) return this.i;
        this.advance();
        lastSignificant = ch;
        continue;
      }
      if (!/\s/.test(ch)) lastSignificant = ch;
      this.advance();
    }
    throw new LexError('模板字符串中的 ${...}  substitution 未闭合', this.pos());
  }

  /** Skip a quoted string while scanning (no cooked value needed). */
  private scanQuotedStringRaw(quote: string): void {
    this.advance();
    while (this.peek() !== undefined) {
      const ch = this.advance();
      if (ch === '\\') {
        if (this.peek() !== undefined) this.advance();
        continue;
      }
      if (ch === quote) return;
      if (ch === '\n' || ch === '\r') {
        throw new LexError('字符串字面量中存在未转义的换行', this.pos());
      }
    }
    throw new LexError('字符串字面量未闭合', this.pos());
  }

  /** Skip a complete nested template literal, including its substitutions. */
  private skipNestedTemplate(): void {
    this.advance(); // opening backtick
    while (this.peek() !== undefined) {
      const ch = this.peek() as string;
      if (ch === '`') {
        this.advance();
        return;
      }
      if (ch === '\\') {
        this.advance();
        if (this.peek() !== undefined) this.advance();
        continue;
      }
      if (ch === '$' && this.peek(1) === '{') {
        this.advance(); this.advance();
        const close = this.scanTemplateSubstitution();
        if (this.src[close] === '}') this.i = close + 1;
        continue;
      }
      this.advance();
    }
    throw new LexError('嵌套模板字符串未闭合', this.pos());
  }

  private regexAllowedAfter(lastSignificant: string): boolean {
    if (lastSignificant === '') return true;
    if ('(,=:[!&|?{;}'.includes(lastSignificant)) return true;
    return false;
  }

  /** Scan a regex literal raw (pattern/flags not interpreted). */
  private scanRegexRaw(): void {
    this.advance(); // opening /
    let inClass = false;
    while (this.peek() !== undefined) {
      const ch = this.advance();
      if (ch === '\\') {
        if (this.peek() !== undefined) this.advance();
        continue;
      }
      if (ch === '[') inClass = true;
      else if (ch === ']') inClass = false;
      else if (ch === '/' && !inClass) return;
      else if (ch === '\n' || ch === '\r') {
        throw new LexError('正则表达式字面量中存在未转义的换行', this.pos());
      }
    }
    throw new LexError('正则表达式字面量未闭合', this.pos());
  }

  private readSlash(start: SourcePos): Token {
    // Division vs regex heuristic based on the previous significant token.
    const prevText = this.prev?.text ?? '';
    const prevKind = this.prev?.kind;
    let regexAllowed = this.prev === null;
    if (prevKind === 'punct') {
      regexAllowed = '(,=:[!&|?{;'.includes(prevText) || prevText === '=>' ||
        prevText === '...';
    } else if (prevKind === 'ident') {
      // Only expression-introducing keywords (return/typeof/case/in/of ...)
      // allow a regex literal; an ordinary identifier is a value position so
      // a following `/` is division (`foo / bar`).
      regexAllowed = KEYWORD_EXPECTS_EXPRESSION.has(prevText);
    }
    if (!regexAllowed) return this.readPunctuator(start);

    this.advance(); // opening slash
    const patternStart = this.i;
    let inClass = false;
    let pattern = '';
    for (;;) {
      const ch = this.peek();
      if (ch === undefined) throw new LexError('正则表达式字面量未闭合', start);
      if (ch === '\n' || ch === '\r') {
        throw new LexError('正则表达式字面量中存在未转义的换行', start);
      }
      if (ch === '\\') {
        pattern += this.advance();
        if (this.peek() !== undefined) pattern += this.advance();
        continue;
      }
      if (ch === '[') inClass = true;
      else if (ch === ']') inClass = false;
      if (ch === '/' && !inClass) {
        this.advance();
        break;
      }
      pattern += this.advance();
    }
    let flags = '';
    while (/[a-z]/i.test(this.peek() ?? '')) {
      flags += this.advance();
    }
    void patternStart;
    return {
      kind: 'regex',
      text: this.src.slice(start.offset, this.i),
      value: { pattern, flags },
      start, end: this.pos(),
    };
  }

  private checkBracketDepth(depth: number): void {
    if (depth > MAX_BRACKET_DEPTH) {
      throw new LexError(
        `源码嵌套深度超过安全上限（${MAX_BRACKET_DEPTH}），已拒绝解析`,
        this.pos(),
      );
    }
  }

  private readPunctuator(start: SourcePos): Token {
    const three = this.src.slice(this.i, this.i + 3);
    if (PUNCTUATORS_3.includes(three)) {
      this.advance(); this.advance(); this.advance();
      this.bumpBracketDepth(three);
      return { kind: 'punct', text: three, value: three, start, end: this.pos() };
    }
    const two = this.src.slice(this.i, this.i + 2);
    if (PUNCTUATORS_2.includes(two)) {
      this.advance(); this.advance();
      this.bumpBracketDepth(two);
      return { kind: 'punct', text: two, value: two, start, end: this.pos() };
    }
    const ch = this.peek() as string;
    if (!PUNCTUATORS_1.has(ch)) {
      throw new LexError(`无法识别的字符 "${ch}"（词法畸形）`, start);
    }
    this.advance();
    this.bumpBracketDepth(ch);
    return { kind: 'punct', text: ch, value: ch, start, end: this.pos() };
  }

  private bumpBracketDepth(text: string): void {
    if (text === '(' || text === '[' || text === '{') {
      this.bracketDepth += 1;
      this.checkBracketDepth(this.bracketDepth);
    } else if (text === ')' || text === ']' || text === '}') {
      this.bracketDepth = Math.max(0, this.bracketDepth - 1);
    }
  }
}
