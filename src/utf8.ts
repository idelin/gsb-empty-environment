/**
 * Minimal zero-dependency UTF-8 decoding and Unicode lexical classification.
 *
 * Only bytes >= 0x80 need decoding: every ECMAScript syntax delimiter is an
 * ASCII byte and UTF-8 continuation bytes can never collide with them, so the
 * hot path stays on a compact ASCII lookup table. Unicode property tests use
 * the runtime's built-in ICU via the `u` flag (no third-party data).
 */

const ID_START_RE = /\p{ID_Start}/u;
const ID_CONTINUE_RE = /\p{ID_Continue}/u;
const WHITE_SPACE_RE = /\p{White_Space}/u;

const ASCII_WHITESPACE = new Uint8Array(128);
for (const code of [0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x20]) {
  ASCII_WHITESPACE[code] = 1;
}

const ASCII_ID_START = new Uint8Array(128);
const ASCII_ID_CONTINUE = new Uint8Array(128);
for (let code = 0x30; code <= 0x39; code += 1) ASCII_ID_CONTINUE[code] = 1;
for (let code = 0x41; code <= 0x5a; code += 1) {
  ASCII_ID_START[code] = 1;
  ASCII_ID_CONTINUE[code] = 1;
}
for (let code = 0x61; code <= 0x7a; code += 1) {
  ASCII_ID_START[code] = 1;
  ASCII_ID_CONTINUE[code] = 1;
}
ASCII_ID_START[0x5f] = 1; // _
ASCII_ID_CONTINUE[0x5f] = 1;
ASCII_ID_START[0x24] = 1; // $
ASCII_ID_CONTINUE[0x24] = 1;

/** ASCII ECMAScript whitespace (tab, LF, VT, FF, CR, space). */
export function isAsciiWhitespace(byte: number): boolean {
  return byte < 0x80 && ASCII_WHITESPACE[byte] === 1;
}

export function isAsciiDigit(byte: number): boolean {
  return byte >= 0x30 && byte <= 0x39;
}

export function isAsciiLetter(byte: number): boolean {
  return (byte >= 0x41 && byte <= 0x5a) || (byte >= 0x61 && byte <= 0x7a);
}

/** Total number of bytes in the UTF-8 sequence starting with `lead`. */
export function utf8SequenceLength(lead: number): number {
  if (lead < 0x80) return 1;
  if ((lead & 0xe0) === 0xc0) return 2;
  if ((lead & 0xf0) === 0xe0) return 3;
  if ((lead & 0xf8) === 0xf0) return 4;
  return 1; // lone continuation byte or invalid lead: consume one byte
}

/** Decode a complete UTF-8 sequence stored in `buffer[0..length)`. */
export function decodeUtf8Sequence(buffer: Uint8Array, length: number): number {
  const lead = buffer[0];
  if (length === 1) return lead;
  if (length === 2) {
    return ((lead & 0x1f) << 6) | (buffer[1] & 0x3f);
  }
  if (length === 3) {
    return ((lead & 0x0f) << 12) | ((buffer[1] & 0x3f) << 6) | (buffer[2] & 0x3f);
  }
  return (
    ((lead & 0x07) << 18) |
    ((buffer[1] & 0x3f) << 12) |
    ((buffer[2] & 0x3f) << 6) |
    (buffer[3] & 0x3f)
  );
}

export function isUnicodeWhitespace(codePoint: number): boolean {
  // U+FEFF is explicitly WhiteSpace in the ECMAScript lexical grammar even
  // though newer Unicode data marks it as a zero-width no-break space.
  if (codePoint === 0xfeff) return true;
  return WHITE_SPACE_RE.test(String.fromCodePoint(codePoint));
}

export function isIdentifierStartCodePoint(codePoint: number): boolean {
  if (codePoint < 0x80) return ASCII_ID_START[codePoint] === 1;
  return ID_START_RE.test(String.fromCodePoint(codePoint));
}

export function isIdentifierContinueCodePoint(codePoint: number): boolean {
  if (codePoint < 0x80) return ASCII_ID_CONTINUE[codePoint] === 1;
  return ID_CONTINUE_RE.test(String.fromCodePoint(codePoint));
}
