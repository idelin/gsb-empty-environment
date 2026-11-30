export interface CharRange {
  lo: number;
  hi: number;
}

export interface CharSet {
  readonly ranges: readonly CharRange[];
}

export const UNICODE_MAX = 0x10ffff;

export const EMPTY_CHARSET: CharSet = { ranges: [] };
export const FULL_CHARSET: CharSet = {
  ranges: [{ lo: 0, hi: UNICODE_MAX }],
};

function normalize(ranges: readonly CharRange[]): CharRange[] {
  const sorted = ranges
    .filter((range) => range.lo <= range.hi)
    .map((range) => ({ lo: range.lo, hi: range.hi }))
    .sort((left, right) => left.lo - right.lo || left.hi - right.hi);
  const merged: CharRange[] = [];
  for (const range of sorted) {
    const previous = merged[merged.length - 1];
    if (previous && range.lo <= previous.hi + 1) {
      previous.hi = Math.max(previous.hi, range.hi);
    } else {
      merged.push(range);
    }
  }
  return merged;
}

export function charset(ranges: readonly CharRange[]): CharSet {
  return { ranges: normalize(ranges) };
}

export function singleton(codepoint: number): CharSet {
  return charset([{ lo: codepoint, hi: codepoint }]);
}

export function union(...sets: readonly CharSet[]): CharSet {
  return charset(sets.flatMap((set) => set.ranges));
}

export function complement(set: CharSet): CharSet {
  const result: CharRange[] = [];
  let cursor = 0;
  for (const range of set.ranges) {
    if (cursor < range.lo) {
      result.push({ lo: cursor, hi: range.lo - 1 });
    }
    cursor = Math.max(cursor, range.hi + 1);
  }
  if (cursor <= UNICODE_MAX) {
    result.push({ lo: cursor, hi: UNICODE_MAX });
  }
  return { ranges: result };
}

export function intersect(left: CharSet, right: CharSet): CharSet {
  const result: CharRange[] = [];
  let leftIndex = 0;
  let rightIndex = 0;
  while (leftIndex < left.ranges.length && rightIndex < right.ranges.length) {
    const a = left.ranges[leftIndex];
    const b = right.ranges[rightIndex];
    const lo = Math.max(a.lo, b.lo);
    const hi = Math.min(a.hi, b.hi);
    if (lo <= hi) {
      result.push({ lo, hi });
    }
    if (a.hi < b.hi) {
      leftIndex += 1;
    } else {
      rightIndex += 1;
    }
  }
  return { ranges: result };
}

export function intersects(left: CharSet, right: CharSet): boolean {
  let leftIndex = 0;
  let rightIndex = 0;
  while (leftIndex < left.ranges.length && rightIndex < right.ranges.length) {
    const a = left.ranges[leftIndex];
    const b = right.ranges[rightIndex];
    if (Math.max(a.lo, b.lo) <= Math.min(a.hi, b.hi)) {
      return true;
    }
    if (a.hi < b.hi) {
      leftIndex += 1;
    } else {
      rightIndex += 1;
    }
  }
  return false;
}

export function isEmpty(set: CharSet): boolean {
  return set.ranges.length === 0;
}

export function contains(set: CharSet, codepoint: number): boolean {
  let lo = 0;
  let hi = set.ranges.length - 1;
  while (lo <= hi) {
    const mid = (lo + hi) >> 1;
    const range = set.ranges[mid];
    if (codepoint < range.lo) {
      hi = mid - 1;
    } else if (codepoint > range.hi) {
      lo = mid + 1;
    } else {
      return true;
    }
  }
  return false;
}

export function firstCodepoint(set: CharSet): string | undefined {
  const range = set.ranges[0];
  return range ? String.fromCodePoint(range.lo) : undefined;
}

export function charsetFromString(value: string): CharSet {
  return union(
    ...Array.from(value, (character) => singleton(character.codePointAt(0) ?? 0)),
  );
}

const DIGIT = charset([{ lo: 0x30, hi: 0x39 }]);
const WORD = charset([
  { lo: 0x30, hi: 0x39 },
  { lo: 0x41, hi: 0x5a },
  { lo: 0x5f, hi: 0x5f },
  { lo: 0x61, hi: 0x7a },
]);
const SPACE = charset([
  { lo: 0x09, hi: 0x0d },
  { lo: 0x20, hi: 0x20 },
  { lo: 0xa0, hi: 0xa0 },
  { lo: 0x1680, hi: 0x1680 },
  { lo: 0x2000, hi: 0x200a },
  { lo: 0x2028, hi: 0x2029 },
  { lo: 0x202f, hi: 0x202f },
  { lo: 0x205f, hi: 0x205f },
  { lo: 0x3000, hi: 0x3000 },
  { lo: 0xfeff, hi: 0xfeff },
]);

export const DIGIT_CHARSET = DIGIT;
export const WORD_CHARSET = WORD;
export const SPACE_CHARSET = SPACE;
export const DOT_CHARSET = complement(
  charset([
    { lo: 0x0a, hi: 0x0a },
    { lo: 0x0d, hi: 0x0d },
    { lo: 0x2028, hi: 0x2029 },
  ]),
);

export function describeCharset(set: CharSet): string {
  if (isEmpty(set)) {
    return "[]";
  }
  if (set.ranges.length === 1 && set.ranges[0].lo === 0 && set.ranges[0].hi === UNICODE_MAX) {
    return "[\\s\\S]";
  }
  return `[${set.ranges
    .map((range) =>
      range.lo === range.hi
        ? escapeCodepoint(range.lo)
        : `${escapeCodepoint(range.lo)}-${escapeCodepoint(range.hi)}`,
    )
    .join("")}]`;
}

function escapeCodepoint(codepoint: number): string {
  if (codepoint >= 0x20 && codepoint <= 0x7e) {
    const character = String.fromCodePoint(codepoint);
    return /[\\\]^-]/.test(character) ? `\\${character}` : character;
  }
  return `\\u{${codepoint.toString(16)}}`;
}

export function boundaryCodepoints(sets: readonly CharSet[]): number[] {
  const boundaries = new Set<number>([0, UNICODE_MAX + 1]);
  for (const set of sets) {
    for (const range of set.ranges) {
      boundaries.add(range.lo);
      boundaries.add(range.hi + 1);
    }
  }
  return [...boundaries].sort((left, right) => left - right);
}

export function representatives(sets: readonly CharSet[]): string[] {
  const boundaries = boundaryCodepoints(sets);
  const result: string[] = [];
  for (let index = 0; index < boundaries.length - 1; index += 1) {
    const lo = boundaries[index];
    const hi = boundaries[index + 1] - 1;
    if (lo <= hi && lo <= UNICODE_MAX) {
      result.push(String.fromCodePoint(lo));
    }
  }
  return [...new Set(result)];
}
