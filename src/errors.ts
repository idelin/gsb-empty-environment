export type ProtocolViolationCode =
  | 'invalid-packet-type'
  | 'invalid-fixed-flags'
  | 'varint-too-long'
  | 'varint-non-canonical'
  | 'truncated-packet'
  | 'truncated-field'
  | 'invalid-utf8'
  | 'invalid-topic-name'
  | 'invalid-property-id'
  | 'unknown-property'
  | 'invalid-property-type'
  | 'duplicate-property'
  | 'property-length-mismatch'
  | 'packet-length-mismatch'
  | 'invalid-reason-code'
  | 'invalid-protocol'
  | 'invalid-topic-filter'
  | 'stream-ended';

export interface ProtocolErrorOptions {
  offset: number;
  code: ProtocolViolationCode | string;
  packetStart?: number;
  field?: string;
  expected?: unknown;
  actual?: unknown;
  cause?: unknown;
}

export class ProtocolError extends Error {
  readonly code: string;
  readonly offset: number;
  readonly absoluteOffset: number;
  readonly byteOffset: number;
  readonly at: number;
  readonly position: number;
  readonly packetStart?: number;
  readonly packetOffset?: number;
  readonly field?: string;
  readonly expected?: unknown;
  readonly actual?: unknown;

  constructor(message: string, options: ProtocolErrorOptions) {
    super(`${message} (offset ${options.offset})`);
    this.name = 'ProtocolError';
    this.code = options.code;
    this.offset = options.offset;
    this.absoluteOffset = options.offset;
    this.byteOffset = options.offset;
    this.at = options.offset;
    this.position = options.offset;
    this.packetStart = options.packetStart;
    this.packetOffset =
      options.packetStart === undefined ? undefined : options.offset - options.packetStart;
    this.field = options.field;
    this.expected = options.expected;
    this.actual = options.actual;

    if (Error.captureStackTrace) {
      Error.captureStackTrace(this, ProtocolError);
    }
  }
}

export function protocolError(
  message: string,
  options: ProtocolErrorOptions,
): ProtocolError {
  return new ProtocolError(message, options);
}
