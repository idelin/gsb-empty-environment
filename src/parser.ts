import type {
  AlternationNode,
  ConcatNode,
  RegexAst,
  RegexNode,
} from "./ast.ts";
import {
  charset,
  charsetFromString,
  complement,
  DIGIT_CHARSET,
  DOT_CHARSET,
  EMPTY_CHARSET,
  FULL_CHARSET,
  SPACE_CHARSET,
  union,
  WORD_CHARSET,
  type CharSet,
} from "./charset.ts";

type EscapeInfo =
  | { kind: "literal"; value: string }
  | { kind: "charset"; charset: CharSet };

export class RegexParseError extends Error {
  readonly index: number;

  constructor(message: string, index: number) {
    super(`${message} at index ${index}`);
    this.name = "RegexParseError";
    this.index = index;
  }
}

export interface ParseOptions {
  maxRepeat?: number;
}

const DEFAULT_MAX_REPEAT = 10_000;

class Parser {
  private index = 0;
  private readonly source: string;
  private readonly maxRepeat: number;

  constructor(source: string, options: ParseOptions) {
    this.source = source;
    this.maxRepeat = options.maxRepeat ?? DEFAULT_MAX_REPEAT;
  }

  parse(): RegexAst {
    const body = this.parseAlternation();
    if (this.index !== this.source.length) {
      if (this.source[this.index] === ")") {
        throw new RegexParseError("Unmatched closing parenthesis", this.index);
      }
      throw new RegexParseError(`Unexpected character ${JSON.stringify(this.source[this.index])}`, this.index);
    }
    return { type: "regex", source: this.source, body };
  }

  private parseAlternation(): RegexNode {
    const alternatives: RegexNode[] = [this.parseConcat()];
    while (this.peek() === "|") {
      this.index += 1;
      alternatives.push(this.parseConcat());
    }
    if (alternatives.length === 1) {
      return alternatives[0];
    }
    const node: AlternationNode = { type: "alternation", alternatives };
    return node;
  }

  private parseConcat(): RegexNode {
    const items: RegexNode[] = [];
    while (this.index < this.source.length) {
      const character = this.peek();
      if (character === "|" || character === ")") {
        break;
      }
      items.push(this.parseRepetition());
    }
    if (items.length === 0) {
      return { type: "empty" };
    }
    if (items.length === 1) {
      return items[0];
    }
    const node: ConcatNode = { type: "concat", items };
    return node;
  }

  private parseRepetition(): RegexNode {
    let atom = this.parseAtom();
    while (this.index < this.source.length) {
      const character = this.peek();
      let quantifier: { min: number; max: number | null } | undefined;
      if (character === "*") {
        quantifier = { min: 0, max: null };
        this.index += 1;
      } else if (character === "+") {
        quantifier = { min: 1, max: null };
        this.index += 1;
      } else if (character === "?") {
        quantifier = { min: 0, max: 1 };
        this.index += 1;
      } else if (character === "{") {
        quantifier = this.parseBraceQuantifier();
      }
      if (!quantifier) {
        break;
      }
      let greedy = true;
      if (this.peek() === "?") {
        greedy = false;
        this.index += 1;
      }
      atom = {
        type: "repeat",
        body: atom,
        min: quantifier.min,
        max: quantifier.max,
        greedy,
      };
      if (this.peek() === "*" || this.peek() === "+" || this.peek() === "?") {
        throw new RegexParseError("Nothing to repeat", this.index);
      }
    }
    return atom;
  }

  private parseBraceQuantifier(): { min: number; max: number | null } {
    const start = this.index;
    this.index += 1;
    const minText = this.readDigits();
    if (minText.length === 0) {
      throw new RegexParseError("Expected repetition lower bound", start);
    }
    let maxText: string | undefined;
    if (this.peek() === ",") {
      this.index += 1;
      maxText = this.readDigits();
    }
    if (this.peek() !== "}") {
      throw new RegexParseError("Unterminated repetition", start);
    }
    this.index += 1;
    const min = Number(minText);
    const max = maxText === undefined ? min : maxText.length === 0 ? null : Number(maxText);
    if (!Number.isSafeInteger(min) || min > this.maxRepeat) {
      throw new RegexParseError(`Repetition lower bound exceeds ${this.maxRepeat}`, start);
    }
    if (max !== null && (!Number.isSafeInteger(max) || max > this.maxRepeat)) {
      throw new RegexParseError(`Repetition upper bound exceeds ${this.maxRepeat}`, start);
    }
    if (max !== null && max < min) {
      throw new RegexParseError("Repetition upper bound is smaller than lower bound", start);
    }
    return { min, max };
  }

  private parseAtom(): RegexNode {
    if (this.index >= this.source.length) {
      throw new RegexParseError("Unexpected end of pattern", this.index);
    }
    const start = this.index;
    const character = this.source[this.index];
    switch (character) {
      case "(":
        return this.parseGroup();
      case "[":
        return this.parseClass();
      case ".":
        this.index += 1;
        return { type: "dot", charset: DOT_CHARSET };
      case "^":
        this.index += 1;
        return { type: "anchor", kind: "start" };
      case "$":
        this.index += 1;
        return { type: "anchor", kind: "end" };
      case "\\":
        return this.parseEscape();
      case ")":
      case "|":
      case "*":
      case "+":
      case "?":
        throw new RegexParseError(`Unexpected ${JSON.stringify(character)}`, start);
      case "{":
        throw new RegexParseError("Nothing to repeat", start);
      default: {
        const value = this.readCodepoint();
        return {
          type: "literal",
          value,
          charset: charsetFromString(value),
        };
      }
    }
  }

  private parseGroup(): RegexNode {
    const start = this.index;
    this.index += 1;
    let capturing = true;
    if (this.peek() === "?") {
      this.index += 1;
      if (this.peek() === ":") {
        this.index += 1;
        capturing = false;
      } else {
        throw new RegexParseError(
          "Only non-capturing groups (?:...) are supported",
          start + 1,
        );
      }
    }
    const body = this.parseAlternation();
    if (this.peek() !== ")") {
      throw new RegexParseError("Unterminated group", start);
    }
    this.index += 1;
    return { type: "group", capturing, body };
  }

  private parseClass(): RegexNode {
    const start = this.index;
    this.index += 1;
    let negated = false;
    if (this.peek() === "^") {
      negated = true;
      this.index += 1;
    }
    if (this.peek() === "]" && this.index + 1 >= this.source.length) {
      this.index += 1;
      return {
        type: "class",
        raw: this.source.slice(start, this.index),
        charset: negated ? FULL_CHARSET : EMPTY_CHARSET,
      };
    }
    const parts: CharSet[] = [];
    let first = true;
    while (this.index < this.source.length) {
      if (this.peek() === "]" && !first) {
        this.index += 1;
        let result = union(...parts);
        if (negated) {
          result = complement(result);
        }
        return {
          type: "class",
          raw: this.source.slice(start, this.index),
          charset: result,
        };
      }
      const left = this.readClassAtom(first);
      first = false;
      if (left.kind === "charset") {
        parts.push(left.charset);
        continue;
      }
      if (
        this.peek() === "-" &&
        this.index + 1 < this.source.length &&
        this.source[this.index + 1] !== "]"
      ) {
        this.index += 1;
        const right = this.readClassAtom(false);
        if (right.kind !== "literal") {
          throw new RegexParseError("Character class escape cannot be a range endpoint", this.index);
        }
        const leftCodepoint = left.value.codePointAt(0) ?? 0;
        const rightCodepoint = right.value.codePointAt(0) ?? 0;
        if (leftCodepoint > rightCodepoint) {
          throw new RegexParseError("Character class range is out of order", this.index);
        }
        parts.push(charset([{ lo: leftCodepoint, hi: rightCodepoint }]));
      } else {
        parts.push(charsetFromString(left.value));
      }
    }
    throw new RegexParseError("Unterminated character class", start);
  }

  private readClassAtom(allowClosingBracket: boolean): EscapeInfo {
    if (this.index >= this.source.length) {
      throw new RegexParseError("Unterminated character class", this.index);
    }
    if (this.peek() === "\\") {
      this.index += 1;
      return this.readEscapeInfo(false);
    }
    if (this.peek() === "]" && !allowClosingBracket) {
      return { kind: "literal", value: "" };
    }
    return { kind: "literal", value: this.readCodepoint() };
  }

  private parseEscape(): RegexNode {
    const start = this.index;
    this.index += 1;
    const escaped = this.readEscapeInfo(true);
    if (escaped.kind === "charset") {
      return {
        type: "class",
        raw: this.source.slice(start, this.index),
        charset: escaped.charset,
      };
    }
    return {
      type: "literal",
      value: escaped.value,
      charset: charsetFromString(escaped.value),
    };
  }

  private readEscapeInfo(outsideClass: boolean): EscapeInfo {
    if (this.index >= this.source.length) {
      throw new RegexParseError("Trailing escape", this.index);
    }
    const character = this.source[this.index];
    this.index += 1;
    switch (character) {
      case "d":
      case "D":
      case "w":
      case "W":
      case "s":
      case "S":
        return { kind: "charset", charset: this.escapeCharset(character) };
      case "n":
        return { kind: "literal", value: "\n" };
      case "r":
        return { kind: "literal", value: "\r" };
      case "t":
        return { kind: "literal", value: "\t" };
      case "f":
        return { kind: "literal", value: "\f" };
      case "v":
        return { kind: "literal", value: "\v" };
      case "0":
        return { kind: "literal", value: "\u0000" };
      case "x": {
        const hex = this.source.slice(this.index, this.index + 2);
        if (!/^[0-9a-fA-F]{2}$/.test(hex)) {
          throw new RegexParseError("Invalid \\x escape", this.index);
        }
        this.index += 2;
        return { kind: "literal", value: String.fromCodePoint(Number.parseInt(hex, 16)) };
      }
      case "u": {
        if (this.peek() === "{") {
          this.index += 1;
          const end = this.source.indexOf("}", this.index);
          if (end < 0) {
            throw new RegexParseError("Unterminated \\u{...} escape", this.index);
          }
          const hex = this.source.slice(this.index, end);
          if (!/^[0-9a-fA-F]{1,6}$/.test(hex)) {
            throw new RegexParseError("Invalid \\u{...} escape", this.index);
          }
          this.index = end + 1;
          return { kind: "literal", value: String.fromCodePoint(Number.parseInt(hex, 16)) };
        }
        const hex = this.source.slice(this.index, this.index + 4);
        if (!/^[0-9a-fA-F]{4}$/.test(hex)) {
          throw new RegexParseError("Invalid \\u escape", this.index);
        }
        this.index += 4;
        return { kind: "literal", value: String.fromCodePoint(Number.parseInt(hex, 16)) };
      }
      case "c": {
        const control = this.source[this.index];
        if (!control || !/[A-Za-z]/.test(control)) {
          throw new RegexParseError("Invalid control escape", this.index);
        }
        this.index += 1;
        return {
          kind: "literal",
          value: String.fromCodePoint(control.toUpperCase().codePointAt(0)! % 32),
        };
      }
      case "b":
        if (outsideClass) {
          throw new RegexParseError("Word-boundary assertions are not supported", this.index - 1);
        }
        return { kind: "literal", value: "\b" };
      case "B":
        if (outsideClass) {
          throw new RegexParseError("Word-boundary assertions are not supported", this.index - 1);
        }
        return { kind: "literal", value: String.fromCodePoint(0x08) };
      default:
        if (/[1-9]/.test(character)) {
          throw new RegexParseError("Backreferences are not supported", this.index - 1);
        }
        return { kind: "literal", value: character };
    }
  }

  private escapeCharset(character: string): CharSet {
    switch (character) {
      case "d":
        return DIGIT_CHARSET;
      case "D":
        return complement(DIGIT_CHARSET);
      case "w":
        return WORD_CHARSET;
      case "W":
        return complement(WORD_CHARSET);
      case "s":
        return SPACE_CHARSET;
      case "S":
        return complement(SPACE_CHARSET);
      default:
        throw new RegexParseError(`Unsupported escape \\${character}`, this.index - 1);
    }
  }

  private readDigits(): string {
    const start = this.index;
    while (/[0-9]/.test(this.peek() ?? "")) {
      this.index += 1;
    }
    return this.source.slice(start, this.index);
  }

  private readCodepoint(): string {
    const codepoint = this.source.codePointAt(this.index);
    if (codepoint === undefined) {
      throw new RegexParseError("Unexpected end of pattern", this.index);
    }
    const value = String.fromCodePoint(codepoint);
    this.index += value.length;
    return value;
  }

  private peek(): string | undefined {
    return this.source[this.index];
  }
}

export function parseRegex(source: string, options: ParseOptions = {}): RegexAst {
  return new Parser(source, options).parse();
}
