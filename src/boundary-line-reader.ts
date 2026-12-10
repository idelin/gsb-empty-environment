import {
  CR,
  HYPHEN,
  LF,
  isHorizontalWhitespace,
} from './byte-utils.ts';
import { MultipartParseError } from './multipart-errors.ts';

type BoundaryLinePhase =
  | 'leadingBreak'
  | 'leadingCr'
  | 'dashOne'
  | 'dashTwo'
  | 'boundary'
  | 'tail'
  | 'normalPadding'
  | 'closeDashOne'
  | 'closePadding'
  | 'endCr'
  | 'complete';

export interface BoundaryLineFeedResult {
  readonly nextPos: number;
  readonly complete: boolean;
  readonly close: boolean;
}

export class BoundaryLineReader {
  readonly startOffset: number;
  close = false;
  complete = false;
  lineEndOffset: number | null = null;

  private phase: BoundaryLinePhase = 'leadingBreak';
  private boundaryMatched = 0;
  private pendingCrEndOffset: number | null = null;
  private readonly boundary: Uint8Array;

  constructor(
    boundary: Uint8Array,
    startOffset: number,
    startsAtDash = false,
  ) {
    this.boundary = boundary;
    this.startOffset = startOffset;
    if (startsAtDash) this.phase = 'dashOne';
  }

  feed(
    bytes: Uint8Array,
    start: number,
    baseOffset: number,
  ): BoundaryLineFeedResult {
    let index = start;

    while (index < bytes.length && !this.complete) {
      const byte = bytes[index];
      const offset = baseOffset + index;

      switch (this.phase) {
        case 'leadingBreak':
          if (byte === CR) {
            this.phase = 'leadingCr';
            index += 1;
          } else if (byte === LF) {
            this.phase = 'dashOne';
            index += 1;
          } else {
            throw new MultipartParseError(
              'INVALID_BOUNDARY_LINE',
              'boundary line must begin with CR or LF',
              offset,
            );
          }
          break;

        case 'leadingCr':
          if (byte === LF) index += 1;
          this.phase = 'dashOne';
          break;

        case 'dashOne':
          if (byte !== HYPHEN) {
            throw new MultipartParseError(
              'INVALID_BOUNDARY_LINE',
              'boundary marker must start with "--"',
              offset,
            );
          }
          this.phase = 'dashTwo';
          index += 1;
          break;

        case 'dashTwo':
          if (byte !== HYPHEN) {
            throw new MultipartParseError(
              'INVALID_BOUNDARY_LINE',
              'boundary marker must start with "--"',
              offset,
            );
          }
          this.phase = 'boundary';
          index += 1;
          break;

        case 'boundary': {
          const expected = this.boundary[this.boundaryMatched];
          if (byte !== expected) {
            throw new MultipartParseError(
              'INVALID_BOUNDARY_LINE',
              'boundary bytes do not match the configured boundary',
              offset,
            );
          }
          this.boundaryMatched += 1;
          index += 1;
          if (this.boundaryMatched === this.boundary.length) {
            this.phase = 'tail';
          }
          break;
        }

        case 'tail':
          if (isHorizontalWhitespace(byte)) {
            this.phase = 'normalPadding';
            index += 1;
          } else if (byte === HYPHEN) {
            this.phase = 'closeDashOne';
            index += 1;
          } else if (byte === CR) {
            this.pendingCrEndOffset = offset + 1;
            this.phase = 'endCr';
            index += 1;
          } else if (byte === LF) {
            this.lineEndOffset = offset + 1;
            this.markComplete();
            index += 1;
          } else {
            throw new MultipartParseError(
              'INVALID_BOUNDARY_LINE',
              'unexpected byte after boundary',
              offset,
            );
          }
          break;

        case 'normalPadding':
          if (isHorizontalWhitespace(byte)) {
            index += 1;
          } else if (byte === CR) {
            this.pendingCrEndOffset = offset + 1;
            this.phase = 'endCr';
            index += 1;
          } else if (byte === LF) {
            this.lineEndOffset = offset + 1;
            this.markComplete();
            index += 1;
          } else {
            throw new MultipartParseError(
              'INVALID_BOUNDARY_LINE',
              'unexpected byte after boundary transport padding',
              offset,
            );
          }
          break;

        case 'closeDashOne':
          if (byte !== HYPHEN) {
            throw new MultipartParseError(
              'INVALID_BOUNDARY_LINE',
              'close delimiter requires "--" after the boundary',
              offset,
            );
          }
          this.close = true;
          this.phase = 'closePadding';
          index += 1;
          break;

        case 'closePadding':
          if (isHorizontalWhitespace(byte)) {
            index += 1;
          } else if (byte === CR) {
            this.pendingCrEndOffset = offset + 1;
            this.phase = 'endCr';
            index += 1;
          } else if (byte === LF) {
            this.lineEndOffset = offset + 1;
            this.markComplete();
            index += 1;
          } else {
            throw new MultipartParseError(
              'INVALID_BOUNDARY_LINE',
              'unexpected byte after close delimiter',
              offset,
            );
          }
          break;

        case 'endCr':
          if (byte === LF) {
            index += 1;
            this.pendingCrEndOffset = offset + 1;
          }
          this.lineEndOffset = this.pendingCrEndOffset;
          this.markComplete();
          break;

        case 'complete':
          break;
      }
    }

    return {
      nextPos: index,
      complete: this.complete,
      close: this.close,
    };
  }

  finish(endOffset: number): void {
    if (this.complete) return;
    if (this.phase === 'endCr') {
      this.lineEndOffset = this.pendingCrEndOffset ?? endOffset;
      this.markComplete();
      return;
    }
    if (
      this.close &&
      (this.phase === 'tail' || this.phase === 'closePadding')
    ) {
      this.lineEndOffset = endOffset;
      this.markComplete();
      return;
    }
    throw new MultipartParseError(
      'BOUNDARY_LINE_INCOMPLETE',
      'boundary delimiter line is incomplete',
      this.startOffset,
    );
  }

  private markComplete(): void {
    this.complete = true;
    this.phase = 'complete';
  }
}

export type BoundaryLineInspection =
  | { readonly status: 'valid'; readonly end: number; readonly close: boolean }
  | {
      readonly status: 'invalid';
      readonly offset: number;
      readonly nextSearch: number;
    }
  | { readonly status: 'incomplete' };

export function inspectBoundaryLine(
  bytes: Uint8Array,
  lineStart: number,
  boundary: Uint8Array,
  startsAtDash = false,
): BoundaryLineInspection {
  const reader = new BoundaryLineReader(boundary, lineStart, startsAtDash);
  try {
    const result = reader.feed(bytes, lineStart, 0);
    if (reader.complete) {
      return {
        status: 'valid',
        end: result.nextPos,
        close: reader.close,
      };
    }
    return { status: 'incomplete' };
  } catch (error) {
    if (!(error instanceof MultipartParseError)) throw error;

    let search = error.offset;
    while (
      search < bytes.length &&
      bytes[search] !== CR &&
      bytes[search] !== LF
    ) {
      search += 1;
    }
    if (search < bytes.length) {
      if (bytes[search] === CR && search + 1 < bytes.length && bytes[search + 1] === LF) {
        search += 2;
      } else {
        search += 1;
      }
    }

    return {
      status: 'invalid',
      offset: error.offset,
      nextSearch: search,
    };
  }
}
