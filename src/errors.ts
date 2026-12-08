import { ViolationCode, type ConstraintViolation } from './types.ts';

export type PathSegment = string | number;

export function formatPath(segments: readonly PathSegment[]): string {
  let path = '';
  for (const segment of segments) {
    if (typeof segment === 'number') path += `[${segment}]`;
    else if (path === '') path = segment;
    else path += `.${segment}`;
  }
  return path;
}

export function formatPointer(segments: readonly PathSegment[]): string {
  if (segments.length === 0) return '';
  return segments
    .map((segment) =>
      `/${String(segment).replaceAll('~', '~0').replaceAll('/', '~1')}`,
    )
    .join('');
}

export interface ViolationInit {
  code: string;
  message: string;
  offset: number;
  byte?: number | null;
  segments?: readonly PathSegment[];
  rule?: string;
  expected?: unknown;
  actual?: unknown;
  rejectedBranches?: ConstraintViolation['rejectedBranches'];
  atEnd?: boolean;
}

export function createViolation(init: ViolationInit): ConstraintViolation {
  const segments = init.segments ?? [];
  const byte = init.byte ?? null;
  return {
    code: init.code,
    message: init.message,
    offset: init.offset,
    position: init.offset + 1,
    byte,
    byteHex: byte === null ? null : `0x${byte.toString(16).padStart(2, '0').toUpperCase()}`,
    path: formatPath(segments),
    pointer: formatPointer(segments),
    segments: [...segments],
    rule: init.rule,
    expected: init.expected,
    actual: init.actual,
    rejectedBranches: init.rejectedBranches,
    atEnd: init.atEnd,
  };
}

export function syntaxViolation(
  offset: number,
  byte: number,
  message: string,
  segments: readonly PathSegment[] = [],
): ConstraintViolation {
  return createViolation({
    code: ViolationCode.SyntaxError,
    message,
    offset,
    byte,
    segments,
    rule: 'json-syntax',
    actual: byte === undefined ? null : byte,
  });
}
