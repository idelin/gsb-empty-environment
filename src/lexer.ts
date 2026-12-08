/**
 * Incremental lexical state machine for TypeScript/JavaScript source.
 *
 * The hot path is a single byte-at-a-time loop with all continuation state in
 * local registers; every transition is a pure function of the previous state
 * and the current byte, so feeding bytes one-by-one, in random fragments, or
 * as one whole buffer yields the identical `(kind, start, end)` stream.
 *
 * Two consumption styles share one core:
 * - `push(chunk): Token[]` allocates Token objects (convenient for hosts that
 *   retain tokens).
 * - `feed(chunk, sink)` delivers `(kind, start, end)` triples through a
 *   callback with no per-token object allocation (high-throughput host path).
 *
 * Offsets are absolute UTF-8 byte offsets (half-open). Token text is never
 * retained: persistent state is O(nesting depth) plus fixed scalars and a
 * 4-byte UTF-8 accumulator (well under 64 KiB for realistic depths).
 *
 * Slash rule: `//` and `/*` are always comments. Otherwise a slash after a
 * value-producing previous significant token is division (`/=` when the next
 * byte is `=`); in every other context it opens a regex literal.
 *
 * Templates use TS-style segmentation (`template` / `template-head` /
 * `template-middle` / `template-tail`); `${` frames and ordinary `{` frames
 * share one LIFO pairing stack. Braces inside strings, template text, regexes
 * and comments are never pushed.
 */

import {
  decodeUtf8Sequence,
  isAsciiDigit,
  isAsciiLetter,
  isAsciiWhitespace,
  isIdentifierContinueCodePoint,
  isIdentifierStartCodePoint,
  isUnicodeWhitespace,
  utf8SequenceLength,
} from './utf8.ts';

export type TokenKind =
  | 'ws'
  | 'comment-line'
  | 'comment-block'
  | 'identifier'
  | 'keyword'
  | 'number'
  | 'string'
  | 'template'
  | 'template-head'
  | 'template-middle'
  | 'template-tail'
  | 'regex'
  | 'punct';

/** A lexical token with half-open absolute UTF-8 byte interval `[start, end)`. */
export interface Token {
  kind: TokenKind;
  start: number;
  end: number;
}

/** Callback sink for the allocation-free `feed` path. */
export type TokenSink = (kind: TokenKind, start: number, end: number) => void;

export type DiagnosticCode =
  | 'unclosed-brace'
  | 'unclosed-interpolation'
  | 'unterminated-template'
  | 'unterminated-string'
  | 'unterminated-regex'
  | 'unterminated-block-comment'
  | 'unmatched-closing-brace';

export interface LexDiagnostic {
  code: DiagnosticCode;
  message: string;
  /** Absolute byte offset where the offending structure starts. */
  start: number;
  /** Absolute byte offset where the structure ends / was detected. */
  end: number;
}

export interface LexerOptions {
  /** Emit `ws` tokens for whitespace runs. Defaults to `true`, which makes the
   *  token stream a contiguous partition of the input byte range. */
  emitWhitespace?: boolean;
}

export interface LexFinishResult {
  /** Tokens flushed from the still-open token at end of stream. */
  tokens: Token[];
  /** All unclosed / mismatched structures with their starting offsets. */
  diagnostics: LexDiagnostic[];
}

/** Category of the previous significant token used for slash disambiguation. */
export const PrevCategory = {
  /** No significant token yet (start of input). */
  None: 0,
  /** Token that can end an expression: identifier, literal, `)`, `]`, `}`. */
  Value: 1,
  /** Token that expects an operand / expression next: operators and openers. */
  Expect: 2,
} as const;

export type PrevCategoryValue = (typeof PrevCategory)[keyof typeof PrevCategory];

// ---- FSM modes -------------------------------------------------------------

const M_CODE = 0;
const M_WS = 1;
const M_LINE_CMT = 2;
const M_BLOCK_CMT = 3;
const M_BLOCK_STAR = 4;
const M_SLASH = 5; // slash byte seen; resolve using the next byte
const M_REGEX = 6;
const M_REGEX_ESC = 7;
const M_REGEX_FLAGS = 8;
const M_STRING_SQ = 9;
const M_STRING_DQ = 10;
const M_STRING_ESC = 11;
const M_TEMPLATE = 12;
const M_TPL_DOLLAR = 13;
const M_TPL_ESC = 14;
const M_IDENT = 15;
const M_NUMBER = 16;
const M_PUNCT = 17;
const M_DOT = 18;
const M_DOT2 = 19;
const M_UTF8 = 20;

// Number scan sub-states.
const N_INT = 0;
const N_FRAC = 1;
const N_EXP = 2;
const N_EXP_DIG = 3;
const N_HEX = 4;
const N_OCT = 5;
const N_BIN = 6;
const N_SUFFIX = 7;

// UTF-8 completion context.
const U_CODE = 0;
const U_IDENT = 1;
const U_WS = 2;

// Brace frame encoding: `(startOffset << 1) | frameKind`.
const F_BRACE = 0;
const F_INTERP = 1;

// ---- Keyword trie (flat transition table) ---------------------------------

const KW_VALUE = PrevCategory.Value;
const KW_EXPECT = PrevCategory.Expect;
const KW_DEAD = -1;

const KW_WORDS: ReadonlyArray<readonly [string, number]> = [
  ['this', KW_VALUE],
  ['true', KW_VALUE],
  ['false', KW_VALUE],
  ['null', KW_VALUE],
  ['super', KW_VALUE],
  ['return', KW_EXPECT],
  ['typeof', KW_EXPECT],
  ['instanceof', KW_EXPECT],
  ['in', KW_EXPECT],
  ['of', KW_EXPECT],
  ['new', KW_EXPECT],
  ['delete', KW_EXPECT],
  ['void', KW_EXPECT],
  ['throw', KW_EXPECT],
  ['else', KW_EXPECT],
  ['do', KW_EXPECT],
  ['yield', KW_EXPECT],
  ['await', KW_EXPECT],
  ['case', KW_EXPECT],
  ['extends', KW_EXPECT],
  ['if', KW_EXPECT],
  ['while', KW_EXPECT],
  ['for', KW_EXPECT],
  ['switch', KW_EXPECT],
  ['catch', KW_EXPECT],
  ['with', KW_EXPECT],
  ['finally', KW_EXPECT],
  ['try', KW_EXPECT],
  ['function', KW_EXPECT],
  ['class', KW_EXPECT],
  ['let', KW_EXPECT],
  ['const', KW_EXPECT],
  ['var', KW_EXPECT],
  ['import', KW_EXPECT],
  ['export', KW_EXPECT],
  ['from', KW_EXPECT],
  ['default', KW_EXPECT],
  ['async', KW_EXPECT],
  ['static', KW_EXPECT],
  ['as', KW_EXPECT],
  ['is', KW_EXPECT],
  ['using', KW_EXPECT],
  ['break', KW_EXPECT],
  ['continue', KW_EXPECT],
  ['debugger', KW_EXPECT],
  ['abstract', KW_EXPECT],
  ['implements', KW_EXPECT],
  ['interface', KW_EXPECT],
  ['package', KW_EXPECT],
  ['private', KW_EXPECT],
  ['protected', KW_EXPECT],
  ['public', KW_EXPECT],
  ['readonly', KW_EXPECT],
  ['declare', KW_EXPECT],
  ['namespace', KW_EXPECT],
  ['type', KW_EXPECT],
  ['keyof', KW_EXPECT],
  ['infer', KW_EXPECT],
  ['satisfies', KW_EXPECT],
];

const kwMaps: Array<Map<number, number>> = [new Map()];
const kwCategory: number[] = [0];
for (const [word, category] of KW_WORDS) {
  let node = 0;
  for (let index = 0; index < word.length; index += 1) {
    const letter = word.charCodeAt(index) - 0x61;
    let next = kwMaps[node].get(letter);
    if (next === undefined) {
      next = kwMaps.length;
      kwMaps[node].set(letter, next);
      kwMaps.push(new Map());
      kwCategory.push(0);
    }
    node = next;
  }
  kwCategory[node] = category;
}
const KW_NEXT = new Int32Array(kwMaps.length * 26).fill(-1);
for (let node = 0; node < kwMaps.length; node += 1) {
  for (const [letter, target] of kwMaps[node]) KW_NEXT[node * 26 + letter] = target;
}
const KW_CAT = Uint8Array.from(kwCategory);

// ---- Punctuator trie -------------------------------------------------------

const PUNCTUATORS: ReadonlyArray<string> = [
  ';', ',', ':', '~', '@', '#', '\\',
  '!', '!=', '!==',
  '=', '==', '===', '=>',
  '<', '<=', '<<', '<<=',
  '>', '>=', '>>', '>>>', '>>=', '>>>=',
  '+', '++', '+=',
  '-', '--', '-=',
  '*', '*=', '**', '**=',
  '%', '%=',
  '&', '&&', '&&=', '&=',
  '|', '||', '||=', '|=',
  '^', '^=',
  '?', '?.', '??', '??=',
];

const punctMaps: Array<Map<number, number>> = [new Map()];
const PUNCT_ROOT = new Map<number, number>();
for (const operator of PUNCTUATORS) {
  let node = 0;
  for (let index = 0; index < operator.length; index += 1) {
    const byte = operator.charCodeAt(index);
    if (index === 0) {
      let target = PUNCT_ROOT.get(byte);
      if (target === undefined) {
        target = punctMaps.length;
        punctMaps.push(new Map());
        PUNCT_ROOT.set(byte, target);
      }
      node = target;
    } else {
      let target = punctMaps[node].get(byte);
      if (target === undefined) {
        target = punctMaps.length;
        punctMaps.push(new Map());
        punctMaps[node].set(byte, target);
      }
      node = target;
    }
  }
}

/**
 * Incremental lexical state machine. One instance consumes a stream split
 * into arbitrary `Uint8Array` slices; call `feed`/`push` per slice and
 * `finish` once at end of input.
 */
export class IncrementalLexer {
  private readonly emitWhitespace: boolean;

  // Persistent state mirrored into `feed` locals and written back per slice.
  private mode: number = M_CODE;
  private consumed = 0;
  private tokenStart = 0;
  private prevCat: PrevCategoryValue = PrevCategory.None;
  private wsStart = 0;
  private commentStart = 0;
  private stringStart = 0;
  private regexStart = 0;
  private strReturnMode: number = M_STRING_SQ;
  private regexClass = 0;
  private templateHead = 1;
  private dollarStart = 0;
  private kwNode: number = 0;
  private numState: number = N_INT;
  private numLeadZero = 0;
  private punctNode: number = 0;
  private dotStage: number = 1; // 1 = leading dot consumed, 2 = `..` seen

  private readonly utfBuffer = new Uint8Array(4);
  private utfN = 0;
  private utfNeed = 1;
  private utfStart = 0;
  private utfContext: number = U_CODE;

  private readonly frames: number[] = [];
  private readonly templateStack: number[] = [];
  private readonly diagnostics: LexDiagnostic[] = [];
  private finished = false;

  constructor(options: LexerOptions = {}) {
    this.emitWhitespace = options.emitWhitespace ?? true;
  }

  get byteOffset(): number {
    return this.consumed;
  }

  get braceDepth(): number {
    return this.frames.length;
  }

  /** Approximate resident working-state size in bytes. */
  stateBytes(): number {
    return this.frames.length * 8 + this.templateStack.length * 8 + this.utfBuffer.byteLength + 160;
  }

  /**
   * High-throughput streaming path: feed one UTF-8 byte view slice and deliver
   * every completed token as a `(kind, start, end)` triple to `sink`.
   */
  feed(chunk: Uint8Array, sink: TokenSink): void {
    if (this.finished) throw new Error('IncrementalLexer.feed: cannot feed after finish()');

    const bytes = chunk;
    const length = bytes.length;
    const base = this.consumed;
    const frames = this.frames;
    const templateStack = this.templateStack;
    const diags = this.diagnostics;
    const utfBuf = this.utfBuffer;
    const emitWs = this.emitWhitespace;

    let mode = this.mode;
    let start = this.tokenStart;
    let prev = this.prevCat;
    let wsStart = this.wsStart;
    let cmtStart = this.commentStart;
    let strStart = this.stringStart;
    let rxStart = this.regexStart;
    let strRet = this.strReturnMode;
    let rxClass = this.regexClass;
    let tplHead = this.templateHead;
    let dolStart = this.dollarStart;
    let kw = this.kwNode;
    let numState = this.numState;
    let leadZero = this.numLeadZero;
    let punct = this.punctNode;
    let dotStage = this.dotStage;
    let utfN = this.utfN;
    let utfNeed = this.utfNeed;
    let utfStart = this.utfStart;
    let utfCtx = this.utfContext;

    let index = 0;
    while (index < length) {
      const byte = bytes[index];
      const pos = base + index;

      switch (mode) {
        case M_CODE: {
          if (isAsciiWhitespace(byte)) {
            wsStart = pos;
            mode = M_WS;
            index += 1;
            break;
          }
          if (byte === 0x2f) {
            start = pos;
            rxStart = pos;
            mode = M_SLASH;
            index += 1;
            break;
          }
          if (byte === 0x60) {
            start = pos;
            tplHead = 1;
            templateStack.push(pos);
            mode = M_TEMPLATE;
            index += 1;
            break;
          }
          if (byte === 0x27 || byte === 0x22) {
            start = pos;
            strStart = pos;
            strRet = byte === 0x27 ? M_STRING_SQ : M_STRING_DQ;
            mode = strRet;
            index += 1;
            break;
          }
          if (isAsciiDigit(byte)) {
            start = pos;
            numState = N_INT;
            leadZero = byte === 0x30 ? 1 : 0;
            mode = M_NUMBER;
            break; // reprocess first digit
          }
          if (byte === 0x2e) {
            start = pos;
            dotStage = 1;
            mode = M_DOT;
            index += 1;
            break;
          }
          if (isAsciiLetter(byte) || byte === 0x5f || byte === 0x24) {
            start = pos;
            kw = 0;
            mode = M_IDENT;
            break; // reprocess first char
          }
          if (byte >= 0x80) {
            utfBuf[0] = byte;
            utfN = 1;
            utfNeed = utf8SequenceLength(byte);
            utfStart = pos;
            utfCtx = U_CODE;
            mode = M_UTF8;
            index += 1;
            break;
          }
          if (byte === 0x7b) {
            sink('punct', pos, pos + 1);
            prev = PrevCategory.Expect;
            frames.push((pos << 1) | F_BRACE);
            index += 1;
            break;
          }
          if (byte === 0x7d) {
            if (frames.length > 0) {
              const topWord = frames[frames.length - 1];
              frames.pop();
              if ((topWord & 1) === F_INTERP) {
                start = pos;
                tplHead = 0;
                mode = M_TEMPLATE;
                index += 1;
                break;
              }
              sink('punct', pos, pos + 1);
              prev = PrevCategory.Value;
              index += 1;
              break;
            }
            sink('punct', pos, pos + 1);
            prev = PrevCategory.Value;
            diags.push({
              code: 'unmatched-closing-brace',
              message: "Unexpected '}' with no matching '{'",
              start: pos,
              end: pos + 1,
            });
            index += 1;
            break;
          }
          if (byte === 0x28) {
            sink('punct', pos, pos + 1);
            prev = PrevCategory.Expect;
            index += 1;
            break;
          }
          if (byte === 0x29) {
            sink('punct', pos, pos + 1);
            prev = PrevCategory.Value;
            index += 1;
            break;
          }
          if (byte === 0x5b) {
            sink('punct', pos, pos + 1);
            prev = PrevCategory.Expect;
            index += 1;
            break;
          }
          if (byte === 0x5d) {
            sink('punct', pos, pos + 1);
            prev = PrevCategory.Value;
            index += 1;
            break;
          }
          const rootNode = PUNCT_ROOT.get(byte);
          if (rootNode !== undefined) {
            start = pos;
            punct = rootNode;
            mode = M_PUNCT;
            index += 1;
            break;
          }
          sink('punct', pos, pos + 1);
          prev = PrevCategory.Expect;
          index += 1;
          break;
        }

        case M_WS: {
          if (isAsciiWhitespace(byte)) {
            index += 1;
            break;
          }
          if (byte >= 0x80) {
            utfBuf[0] = byte;
            utfN = 1;
            utfNeed = utf8SequenceLength(byte);
            utfStart = pos;
            utfCtx = U_WS;
            mode = M_UTF8;
            index += 1;
            break;
          }
          if (emitWs) sink('ws', wsStart, pos);
          mode = M_CODE;
          break; // reprocess
        }

        case M_LINE_CMT: {
          if (byte === 0x0a || byte === 0x0d) {
            sink('comment-line', cmtStart, pos);
            mode = M_CODE;
            break; // reprocess terminator as whitespace
          }
          index += 1;
          break;
        }

        case M_BLOCK_CMT: {
          if (byte === 0x2a) mode = M_BLOCK_STAR;
          index += 1;
          break;
        }

        case M_BLOCK_STAR: {
          if (byte === 0x2f) {
            sink('comment-block', cmtStart, pos + 1);
            mode = M_CODE;
            index += 1;
          } else if (byte === 0x2a) {
            index += 1; // stay in star state
          } else {
            mode = M_BLOCK_CMT;
            index += 1;
          }
          break;
        }

        case M_SLASH: {
          if (byte === 0x2f) {
            cmtStart = start;
            mode = M_LINE_CMT;
            index += 1;
            break;
          }
          if (byte === 0x2a) {
            cmtStart = start;
            mode = M_BLOCK_CMT;
            index += 1;
            break;
          }
          if (prev === PrevCategory.Value) {
            if (byte === 0x3d) {
              sink('punct', start, pos + 1);
              prev = PrevCategory.Expect;
              mode = M_CODE;
              index += 1;
            } else {
              sink('punct', start, pos);
              prev = PrevCategory.Expect;
              mode = M_CODE;
              break; // reprocess following byte
            }
            break;
          }
          rxStart = start;
          rxClass = 0;
          mode = M_REGEX;
          break; // reprocess first regex body byte
        }

        case M_REGEX: {
          if (byte === 0x5c) {
            mode = M_REGEX_ESC;
            index += 1;
            break;
          }
          if (byte === 0x5b) {
            rxClass = 1;
            index += 1;
            break;
          }
          if (byte === 0x5d) {
            if (rxClass) rxClass = 0;
            index += 1;
            break;
          }
          if (byte === 0x2f) {
            if (!rxClass) {
              mode = M_REGEX_FLAGS;
              index += 1;
              break;
            }
            index += 1;
            break;
          }
          if (byte === 0x0a || byte === 0x0d) {
            sink('regex', rxStart, pos);
            diags.push({
              code: 'unterminated-regex',
              message: 'Unterminated regular expression literal (raw line break)',
              start: rxStart,
              end: pos,
            });
            prev = PrevCategory.Value;
            mode = M_CODE;
            break;
          }
          index += 1;
          break;
        }

        case M_REGEX_ESC: {
          mode = M_REGEX;
          index += 1;
          break;
        }

        case M_REGEX_FLAGS: {
          if (isAsciiLetter(byte)) {
            index += 1;
            break;
          }
          sink('regex', rxStart, pos);
          prev = PrevCategory.Value;
          mode = M_CODE;
          break; // reprocess first non-flag byte
        }

        case M_STRING_SQ:
        case M_STRING_DQ: {
          const quote = mode === M_STRING_SQ ? 0x27 : 0x22;
          if (byte === 0x5c) {
            strRet = mode;
            mode = M_STRING_ESC;
            index += 1;
            break;
          }
          if (byte === quote) {
            sink('string', strStart, pos + 1);
            prev = PrevCategory.Value;
            mode = M_CODE;
            index += 1;
            break;
          }
          if (byte === 0x0a || byte === 0x0d) {
            sink('string', strStart, pos);
            diags.push({
              code: 'unterminated-string',
              message: 'Unterminated string literal (raw line break)',
              start: strStart,
              end: pos,
            });
            prev = PrevCategory.Value;
            mode = M_CODE;
            break;
          }
          index += 1;
          break;
        }

        case M_STRING_ESC: {
          mode = strRet;
          index += 1;
          break;
        }

        case M_TEMPLATE: {
          if (byte === 0x5c) {
            mode = M_TPL_ESC;
            index += 1;
            break;
          }
          if (byte === 0x60) {
            sink(tplHead ? 'template' : 'template-tail', start, pos + 1);
            templateStack.pop();
            prev = PrevCategory.Value;
            mode = M_CODE;
            index += 1;
            break;
          }
          if (byte === 0x24) {
            dolStart = pos;
            mode = M_TPL_DOLLAR;
            index += 1;
            break;
          }
          index += 1;
          break;
        }

        case M_TPL_ESC: {
          mode = M_TEMPLATE;
          index += 1;
          break;
        }

        case M_TPL_DOLLAR: {
          if (byte === 0x7b) {
            sink(tplHead ? 'template-head' : 'template-middle', start, pos + 1);
            frames.push((dolStart << 1) | F_INTERP);
            tplHead = 0;
            prev = PrevCategory.Expect;
            mode = M_CODE;
            index += 1;
            break;
          }
          mode = M_TEMPLATE;
          break; // `$` literal; reprocess current byte as text
        }

        case M_IDENT: {
          if (byte < 0x80) {
            if (isAsciiLetter(byte)) {
              if (byte >= 0x61 && kw >= 0) {
                kw = KW_NEXT[kw * 26 + (byte - 0x61)];
              } else if (byte < 0x61) {
                kw = KW_DEAD;
              }
              index += 1;
              break;
            }
            if (isAsciiDigit(byte) || byte === 0x5f || byte === 0x24) {
              kw = KW_DEAD;
              index += 1;
              break;
            }
            const category = kw >= 0 ? KW_CAT[kw] : 0;
            if (category === KW_VALUE || category === KW_EXPECT) {
              sink('keyword', start, pos);
              prev = category;
            } else {
              sink('identifier', start, pos);
              prev = PrevCategory.Value;
            }
            mode = M_CODE;
            break; // reprocess delimiter
          }
          utfBuf[0] = byte;
          utfN = 1;
          utfNeed = utf8SequenceLength(byte);
          utfStart = pos;
          utfCtx = U_IDENT;
          mode = M_UTF8;
          index += 1;
          break;
        }

        case M_NUMBER: {
          const digit = isAsciiDigit(byte);
          let endNumber = false;
          switch (numState) {
            case N_INT:
              if (digit) leadZero = leadZero && byte === 0x30 ? 1 : 0;
              else if (byte === 0x5f) { /* separator */ }
              else if (byte === 0x2e) numState = N_FRAC;
              else if (byte === 0x65 || byte === 0x45) numState = N_EXP;
              else if ((byte === 0x78 || byte === 0x58) && leadZero) numState = N_HEX;
              else if ((byte === 0x6f || byte === 0x4f) && leadZero) numState = N_OCT;
              else if ((byte === 0x62 || byte === 0x42) && leadZero) numState = N_BIN;
              else if (byte === 0x6e) numState = N_SUFFIX;
              else endNumber = true;
              break;
            case N_FRAC:
              if (digit || byte === 0x5f) { /* continue */ }
              else if (byte === 0x65 || byte === 0x45) numState = N_EXP;
              else endNumber = true;
              break;
            case N_EXP:
              if (digit || byte === 0x2b || byte === 0x2d) numState = N_EXP_DIG;
              else endNumber = true;
              break;
            case N_EXP_DIG:
              if (digit || byte === 0x5f) { /* continue */ }
              else endNumber = true;
              break;
            case N_HEX:
              if (digit || (byte >= 0x61 && byte <= 0x66) || (byte >= 0x41 && byte <= 0x46) || byte === 0x5f) {
                /* continue */
              } else if (byte === 0x6e) numState = N_SUFFIX;
              else endNumber = true;
              break;
            case N_OCT:
              if ((byte >= 0x30 && byte <= 0x37) || byte === 0x5f) { /* continue */ }
              else if (byte === 0x6e) numState = N_SUFFIX;
              else endNumber = true;
              break;
            case N_BIN:
              if (byte === 0x30 || byte === 0x31 || byte === 0x5f) { /* continue */ }
              else if (byte === 0x6e) numState = N_SUFFIX;
              else endNumber = true;
              break;
            case N_SUFFIX:
              endNumber = true;
              break;
            default:
              endNumber = true;
          }
          if (endNumber) {
            sink('number', start, pos);
            prev = PrevCategory.Value;
            mode = M_CODE;
            break; // reprocess delimiter
          }
          index += 1;
          break;
        }

        case M_PUNCT: {
          const target = punctMaps[punct].get(byte);
          if (target !== undefined) {
            punct = target;
            index += 1;
            break;
          }
          sink('punct', start, pos);
          prev = PrevCategory.Expect;
          mode = M_CODE;
          break; // reprocess terminating byte
        }

        case M_DOT: {
          if (isAsciiDigit(byte)) {
            numState = N_FRAC;
            mode = M_NUMBER;
            break; // reprocess digit
          }
          if (byte === 0x2e) {
            dotStage = 2;
            mode = M_DOT2;
            index += 1;
            break;
          }
          sink('punct', start, pos);
          prev = PrevCategory.Expect;
          mode = M_CODE;
          break;
        }

        case M_DOT2: {
          if (byte === 0x2e) {
            sink('punct', start, pos + 1);
            prev = PrevCategory.Expect;
            mode = M_CODE;
            index += 1;
          } else {
            sink('punct', start, pos);
            prev = PrevCategory.Expect;
            mode = M_CODE;
            break;
          }
          break;
        }

        case M_UTF8: {
          utfBuf[utfN] = byte;
          utfN += 1;
          if (utfN < utfNeed) {
            index += 1;
            break;
          }
          const cp = decodeUtf8Sequence(utfBuf, utfNeed);
          const seqStart = utfStart;
          const seqLen = utfNeed;
          utfN = 0;
          utfNeed = 1;

          if (utfCtx === U_CODE) {
            if (isIdentifierStartCodePoint(cp)) {
              start = seqStart;
              kw = KW_DEAD;
              mode = M_IDENT;
            } else if (isUnicodeWhitespace(cp)) {
              wsStart = seqStart;
              mode = M_WS;
            } else {
              sink('punct', seqStart, seqStart + seqLen);
              prev = PrevCategory.Expect;
              mode = M_CODE;
            }
          } else if (utfCtx === U_IDENT) {
            if (isIdentifierContinueCodePoint(cp)) {
              mode = M_IDENT;
            } else {
              const category = kw >= 0 ? KW_CAT[kw] : 0;
              if (category === KW_VALUE || category === KW_EXPECT) {
                sink('keyword', start, seqStart);
                prev = category;
              } else {
                sink('identifier', start, seqStart);
                prev = PrevCategory.Value;
              }
              if (isIdentifierStartCodePoint(cp)) {
                start = seqStart;
                kw = KW_DEAD;
                mode = M_IDENT;
              } else if (isUnicodeWhitespace(cp)) {
                wsStart = seqStart;
                mode = M_WS;
              } else {
                sink('punct', seqStart, seqStart + seqLen);
                prev = PrevCategory.Expect;
                mode = M_CODE;
              }
            }
          } else {
            if (isUnicodeWhitespace(cp)) {
              mode = M_WS;
            } else {
              if (emitWs) sink('ws', wsStart, seqStart);
              if (isIdentifierStartCodePoint(cp)) {
                start = seqStart;
                kw = KW_DEAD;
                mode = M_IDENT;
              } else {
                sink('punct', seqStart, seqStart + seqLen);
                prev = PrevCategory.Expect;
                mode = M_CODE;
              }
            }
          }
          index += 1;
          break;
        }

        default:
          mode = M_CODE;
          index += 1;
      }
    }

    this.mode = mode;
    this.tokenStart = start;
    this.prevCat = prev;
    this.wsStart = wsStart;
    this.commentStart = cmtStart;
    this.stringStart = strStart;
    this.regexStart = rxStart;
    this.strReturnMode = strRet;
    this.regexClass = rxClass;
    this.templateHead = tplHead;
    this.dollarStart = dolStart;
    this.kwNode = kw;
    this.numState = numState;
    this.numLeadZero = leadZero;
    this.punctNode = punct;
    this.dotStage = dotStage;
    this.utfN = utfN;
    this.utfNeed = utfNeed;
    this.utfStart = utfStart;
    this.utfContext = utfCtx;
    this.consumed = base + length;
  }

  /** Feed a slice and collect Token objects (convenience wrapper over `feed`). */
  push(chunk: Uint8Array): Token[] {
    if (this.finished) throw new Error('IncrementalLexer.push: cannot push after finish()');
    const tokens: Token[] = [];
    this.feed(chunk, (kind, start, end) => {
      tokens.push({ kind, start, end });
    });
    return tokens;
  }

  /** Flush the open token and report every unclosed structure. */
  finish(): LexFinishResult {
    if (this.finished) return { tokens: [], diagnostics: this.diagnostics };
    this.finished = true;

    const tokens: Token[] = [];
    const end = this.consumed;

    switch (this.mode) {
      case M_CODE:
        break;
      case M_WS:
        if (this.emitWhitespace) tokens.push({ kind: 'ws', start: this.wsStart, end });
        break;
      case M_IDENT: {
        const category = this.kwNode >= 0 ? KW_CAT[this.kwNode] : 0;
        tokens.push({
          kind: category === KW_VALUE || category === KW_EXPECT ? 'keyword' : 'identifier',
          start: this.tokenStart,
          end,
        });
        break;
      }
      case M_NUMBER:
        tokens.push({ kind: 'number', start: this.tokenStart, end });
        break;
      case M_LINE_CMT:
        tokens.push({ kind: 'comment-line', start: this.commentStart, end });
        break;
      case M_BLOCK_CMT:
      case M_BLOCK_STAR:
        tokens.push({ kind: 'comment-block', start: this.commentStart, end });
        this.diagnostics.push({
          code: 'unterminated-block-comment',
          message: 'Unterminated block comment',
          start: this.commentStart,
          end,
        });
        break;
      case M_SLASH:
      case M_PUNCT:
      case M_DOT:
      case M_DOT2:
        tokens.push({ kind: 'punct', start: this.tokenStart, end });
        break;
      case M_REGEX:
      case M_REGEX_ESC:
        tokens.push({ kind: 'regex', start: this.regexStart, end });
        this.diagnostics.push({
          code: 'unterminated-regex',
          message: 'Unterminated regular expression literal',
          start: this.regexStart,
          end,
        });
        break;
      case M_REGEX_FLAGS:
        tokens.push({ kind: 'regex', start: this.regexStart, end });
        break;
      case M_STRING_SQ:
      case M_STRING_DQ:
      case M_STRING_ESC:
        tokens.push({ kind: 'string', start: this.stringStart, end });
        this.diagnostics.push({
          code: 'unterminated-string',
          message: 'Unterminated string literal',
          start: this.stringStart,
          end,
        });
        break;
      case M_TEMPLATE:
      case M_TPL_DOLLAR:
      case M_TPL_ESC:
        tokens.push({
          kind: this.templateHead ? 'template' : 'template-tail',
          start: this.tokenStart,
          end,
        });
        break;
      case M_UTF8: {
        if (this.utfContext === U_CODE) {
          tokens.push({ kind: 'punct', start: this.utfStart, end });
        } else if (this.utfContext === U_IDENT) {
          const category = this.kwNode >= 0 ? KW_CAT[this.kwNode] : 0;
          tokens.push({
            kind: category === KW_VALUE || category === KW_EXPECT ? 'keyword' : 'identifier',
            start: this.tokenStart,
            end,
          });
        } else if (this.emitWhitespace) {
          tokens.push({ kind: 'ws', start: this.wsStart, end });
        }
        break;
      }
      default:
        break;
    }

    for (const word of this.frames) {
      const frameKind = word & 1;
      const openPos = word >>> 1;
      if (frameKind === F_INTERP) {
        this.diagnostics.push({
          code: 'unclosed-interpolation',
          message: 'Unclosed template interpolation "${ ... }"',
          start: openPos,
          end: openPos + 2,
        });
      } else {
        this.diagnostics.push({
          code: 'unclosed-brace',
          message: "Unclosed '{'",
          start: openPos,
          end: openPos + 1,
        });
      }
    }

    for (const openPos of this.templateStack) {
      this.diagnostics.push({
        code: 'unterminated-template',
        message: 'Unterminated template literal (missing closing backtick)',
        start: openPos,
        end: openPos + 1,
      });
    }

    this.diagnostics.sort((left, right) => {
      if (left.start !== right.start) return left.start - right.start;
      if (left.code < right.code) return -1;
      if (left.code > right.code) return 1;
      return 0;
    });

    return { tokens, diagnostics: this.diagnostics.slice() };
  }
}

export interface TokenizeResult {
  tokens: Token[];
  diagnostics: LexDiagnostic[];
}

function toBytes(input: Uint8Array | string): Uint8Array {
  return typeof input === 'string' ? new TextEncoder().encode(input) : input;
}

/** Lex a complete input in one shot. Returns range-only tokens. */
export function tokenize(input: Uint8Array | string, options?: LexerOptions): Token[] {
  const lexer = new IncrementalLexer(options);
  const tokens = lexer.push(toBytes(input));
  const finished = lexer.finish();
  return tokens.concat(finished.tokens);
}

/** Lex a complete input and return both tokens and end-of-stream diagnostics. */
export function tokenizeDetailed(input: Uint8Array | string, options?: LexerOptions): TokenizeResult {
  const lexer = new IncrementalLexer(options);
  const bytes = toBytes(input);
  const tokens = lexer.push(bytes);
  const finished = lexer.finish();
  return { tokens: tokens.concat(finished.tokens), diagnostics: finished.diagnostics };
}

/** Feed an iterable of chunks through a fresh lexer and collect the full stream. */
export function lexChunks(chunks: Iterable<Uint8Array>, options?: LexerOptions): TokenizeResult {
  const lexer = new IncrementalLexer(options);
  const tokens: Token[] = [];
  for (const chunk of chunks) {
    lexer.feed(chunk, (kind, start, end) => tokens.push({ kind, start, end }));
  }
  const finished = lexer.finish();
  for (const token of finished.tokens) tokens.push(token);
  return { tokens, diagnostics: finished.diagnostics };
}

/** Decode the source text covered by a token (UTF-8). */
export function decodeToken(source: Uint8Array | string, token: Token): string {
  const bytes = toBytes(source);
  return new TextDecoder('utf-8').decode(bytes.subarray(token.start, token.end));
}

/** Copy the raw UTF-8 bytes covered by a token. */
export function sliceTokenBytes(source: Uint8Array, token: Token): Uint8Array {
  return source.subarray(token.start, token.end);
}

/** Nominal resident-state budget; the machine stays well below it. */
export const RESIDENT_STATE_LIMIT = 64 * 1024;

/** Convenience alias for the one-shot lexer. */
export const lex = tokenize;

export default IncrementalLexer;
