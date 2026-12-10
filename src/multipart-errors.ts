export type MultipartErrorCode =
  | 'INVALID_BOUNDARY'
  | 'INVALID_BOUNDARY_LINE'
  | 'BOUNDARY_NOT_FOUND'
  | 'BOUNDARY_LINE_INCOMPLETE'
  | 'HEADER_BLOCK_INCOMPLETE'
  | 'INVALID_HEADER'
  | 'INVALID_HEADER_FOLD'
  | 'HEADER_TOO_LARGE'
  | 'NESTING_LIMIT_EXCEEDED'
  | 'PARSER_FINISHED'
  | 'INVALID_CHUNK';

export interface MultipartErrorDetails {
  readonly line?: number;
  readonly column?: number;
  readonly depth?: number;
  readonly maxDepth?: number;
  readonly path?: readonly number[];
  readonly cause?: unknown;
}

export class MultipartParseError extends Error {
  readonly code: MultipartErrorCode;
  readonly offset: number;
  readonly byteOffset: number;
  readonly position: number;
  readonly line?: number;
  readonly column?: number;
  readonly depth?: number;
  readonly maxDepth?: number;
  readonly path?: readonly number[];

  constructor(
    code: MultipartErrorCode,
    message: string,
    offset: number,
    details: MultipartErrorDetails = {},
  ) {
    super(`${code} at byte offset ${offset}: ${message}`, {
      cause: details.cause,
    });
    this.name = 'MultipartParseError';
    this.code = code;
    this.offset = offset;
    this.byteOffset = offset;
    this.position = offset;
    if (details.line !== undefined) this.line = details.line;
    if (details.column !== undefined) this.column = details.column;
    if (details.depth !== undefined) this.depth = details.depth;
    if (details.maxDepth !== undefined) this.maxDepth = details.maxDepth;
    if (details.path !== undefined) this.path = details.path;
    const errorConstructor = Error as ErrorConstructor & {
      captureStackTrace?: (
        targetObject: object,
        constructorOpt?: unknown,
      ) => void;
    };
    errorConstructor.captureStackTrace?.(this, MultipartParseError);
  }
}
