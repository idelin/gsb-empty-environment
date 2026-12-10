import {
  concatBytes,
  decodeLatin1,
  isHorizontalWhitespace,
  matchLineEnding,
} from './byte-utils.ts';
import { MultipartParseError } from './multipart-errors.ts';
import type { HeaderField } from './multipart-types.ts';

export interface HeaderSeparator {
  readonly start: number;
  readonly end: number;
  readonly empty: boolean;
}

export function findHeaderSeparator(
  bytes: Uint8Array,
  start: number,
  options: { readonly allowLeadingEmpty?: boolean } = {},
): HeaderSeparator | null {
  if (start >= bytes.length) return null;

  let separator: HeaderSeparator | null = null;
  const firstLineEnding = matchLineEnding(bytes, start);
  if (options.allowLeadingEmpty === true && firstLineEnding > 0) {
    separator = { start, end: start + firstLineEnding, empty: true };
  } else {
  let index = start;
  while (index < bytes.length) {
    const first = matchLineEnding(bytes, index);
    if (first > 0) {
      const secondStart = index + first;
      const second = matchLineEnding(bytes, secondStart);
      if (second > 0) {
        separator = { start: index, end: secondStart + second, empty: false };
        break;
      }
      index = secondStart;
      continue;
    }
    index += 1;
  }
  }

  if (
    separator !== null &&
    separator.end === bytes.length &&
    bytes[separator.end - 1] === 0x0d
  ) {
    return null;
  }
  return separator;
}

interface MutableHeaderField {
  name: string;
  rawName: Uint8Array;
  startOffset: number;
  nameOffset: number;
  valueOffset: number;
  parts: Uint8Array[];
  folded: boolean;
}

const HEADER_NAME_PATTERN = /^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/;
const COLON = 0x3a;

export function parseHeaderBlock(
  rawHeaders: Uint8Array,
  baseOffset: number,
): HeaderField[] {
  const builders: MutableHeaderField[] = [];
  let current: MutableHeaderField | null = null;
  let lineStart = 0;
  let index = 0;

  const parseLine = (lineEnd: number): void => {
    const absoluteStart = baseOffset + lineStart;
    const firstByte = rawHeaders[lineStart];

    if (isHorizontalWhitespace(firstByte)) {
      if (current === null) {
        throw new MultipartParseError(
          'INVALID_HEADER_FOLD',
          'obsolete header folding starts before any header field',
          absoluteStart,
          { column: 1 },
        );
      }
      current.folded = true;
      current.parts.push(rawHeaders.subarray(lineStart, lineEnd));
      return;
    }

    let colonIndex = -1;
    for (let cursor = lineStart; cursor < lineEnd; cursor += 1) {
      if (rawHeaders[cursor] === COLON) {
        colonIndex = cursor;
        break;
      }
    }

    if (colonIndex === -1) {
      throw new MultipartParseError(
        'INVALID_HEADER',
        'header field line is missing a colon',
        absoluteStart,
      );
    }

    const rawName = rawHeaders.subarray(lineStart, colonIndex);
    const name = decodeLatin1(rawName);
    if (!HEADER_NAME_PATTERN.test(name)) {
      throw new MultipartParseError(
        'INVALID_HEADER',
        `invalid header field name ${JSON.stringify(name)}`,
        baseOffset + lineStart,
      );
    }

    current = {
      name,
      rawName,
      startOffset: absoluteStart,
      nameOffset: absoluteStart,
      valueOffset: baseOffset + colonIndex + 1,
      parts: [rawHeaders.subarray(colonIndex + 1, lineEnd)],
      folded: false,
    };
    builders.push(current);
  };

  while (index < rawHeaders.length) {
    const byte = rawHeaders[index];
    if (byte === 0x0d || byte === 0x0a) {
      const lineEnd = index;
      if (lineEnd === lineStart) break;
      parseLine(lineEnd);
      const endingLength = matchLineEnding(rawHeaders, index);
      index += endingLength;
      lineStart = index;
      continue;
    }
    index += 1;
  }

  if (lineStart < rawHeaders.length) {
    const remaining = rawHeaders.subarray(lineStart);
    const hasContent = Array.from(remaining).some(
      (byte) => byte !== 0x0d && byte !== 0x0a,
    );
    if (hasContent) parseLine(rawHeaders.length);
  }

  return builders.map((builder) => {
    const rawValue = concatBytes(builder.parts);
    let valueStart = 0;
    let valueEnd = rawValue.length;
    while (
      valueStart < valueEnd &&
      isHorizontalWhitespace(rawValue[valueStart])
    ) {
      valueStart += 1;
    }
    while (
      valueEnd > valueStart &&
      isHorizontalWhitespace(rawValue[valueEnd - 1])
    ) {
      valueEnd -= 1;
    }

    return {
      name: builder.name,
      value: decodeLatin1(rawValue.subarray(valueStart, valueEnd)),
      rawName: builder.rawName,
      rawValue,
      startOffset: builder.startOffset,
      nameOffset: builder.nameOffset,
      valueOffset: builder.valueOffset,
      folded: builder.folded,
    } satisfies HeaderField;
  });
}
