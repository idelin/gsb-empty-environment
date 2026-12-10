import {
  CR,
  HYPHEN,
  LF,
  buildKmpPrefix,
  concatBytes,
  isBoundaryTailStart,
} from './byte-utils.ts';

export interface BoundaryCandidate {
  readonly lineStart: number;
  readonly markerEnd: number;
  readonly startsAtDash: boolean;
}

export function createDashBoundaryPattern(
  boundary: Uint8Array,
): Uint8Array {
  return concatBytes([new Uint8Array([HYPHEN, HYPHEN]), boundary]);
}

export function createLineAnchorPattern(
  dashBoundary: Uint8Array,
): Uint8Array {
  return concatBytes([new Uint8Array([LF]), dashBoundary]);
}

export function createCarriageAnchorPattern(
  dashBoundary: Uint8Array,
): Uint8Array {
  return concatBytes([new Uint8Array([CR]), dashBoundary]);
}

export function findAnchorCandidate(
  bytes: Uint8Array,
  start: number,
  anchorPattern: Uint8Array,
  prefix: Uint32Array = buildKmpPrefix(anchorPattern),
): BoundaryCandidate | null {
  let matched = 0;

  for (let index = start; index < bytes.length; index += 1) {
    const byte = bytes[index];

    while (matched > 0 && byte !== anchorPattern[matched]) {
      matched = prefix[matched - 1];
    }
    if (byte === anchorPattern[matched]) {
      matched += 1;
    }

    if (matched !== anchorPattern.length) continue;

    const anchorStart = index - anchorPattern.length + 1;
    const markerEnd = index + 1;
    const nextByte = markerEnd < bytes.length ? bytes[markerEnd] : undefined;

    if (nextByte === undefined || isBoundaryTailStart(nextByte)) {
      const lineStart =
        anchorPattern[0] === LF &&
        anchorStart > 0 &&
        bytes[anchorStart - 1] === CR
          ? anchorStart - 1
          : anchorStart;
      return { lineStart, markerEnd, startsAtDash: false };
    }

    matched = prefix[matched - 1];
  }

  return null;
}

export function matchDashBoundaryAt(
  bytes: Uint8Array,
  start: number,
  dashPattern: Uint8Array,
): BoundaryCandidate | null {
  if (start < 0 || start + dashPattern.length > bytes.length) return null;

  for (let index = 0; index < dashPattern.length; index += 1) {
    if (bytes[start + index] !== dashPattern[index]) return null;
  }

  const markerEnd = start + dashPattern.length;
  if (
    markerEnd < bytes.length &&
    !isBoundaryTailStart(bytes[markerEnd])
  ) {
    return null;
  }

  return { lineStart: start, markerEnd, startsAtDash: true };
}
