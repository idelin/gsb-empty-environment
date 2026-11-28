export const QPACK_DECOMPRESSION_FAILED = 0x200;
export const QPACK_ENCODER_STREAM_ERROR = 0x201;
export const QPACK_DECODER_STREAM_ERROR = 0x202;

export const QpackErrorCodes = {
  DECOMPRESSION_FAILED: "QPACK_DECOMPRESSION_FAILED",
  ENCODER_STREAM_ERROR: "QPACK_ENCODER_STREAM_ERROR",
  DECODER_STREAM_ERROR: "QPACK_DECODER_STREAM_ERROR",
} as const;

export type QpackErrorCode =
  (typeof QpackErrorCodes)[keyof typeof QpackErrorCodes];

export class QpackError extends Error {
  readonly code: QpackErrorCode;
  readonly http3ErrorCode: number;
  readonly errorCode: number;

  constructor(
    message: string,
    code: QpackErrorCode,
    http3ErrorCode: number,
  ) {
    super(`${code}: ${message}`);
    this.name = "QpackError";
    this.code = code;
    this.http3ErrorCode = http3ErrorCode;
    this.errorCode = http3ErrorCode;
  }
}

export class QpackDecompressionError extends QpackError {
  constructor(message: string) {
    super(
      message,
      QpackErrorCodes.DECOMPRESSION_FAILED,
      QPACK_DECOMPRESSION_FAILED,
    );
    this.name = "QpackDecompressionError";
  }
}

export class QpackBlockedStreamsError extends QpackDecompressionError {
  readonly maxBlockedStreams: number;
  readonly attemptedBlockedStreams: number;

  constructor(
    maxBlockedStreams: number,
    attemptedBlockedStreams = maxBlockedStreams + 1,
  ) {
    super(
      `blocked stream limit exceeded: SETTINGS_QPACK_BLOCKED_STREAMS=${maxBlockedStreams}`,
    );
    this.name = "QpackBlockedStreamsError";
    this.maxBlockedStreams = maxBlockedStreams;
    this.attemptedBlockedStreams = attemptedBlockedStreams;
  }
}

export class QpackEncoderStreamError extends QpackError {
  constructor(message: string) {
    super(
      message,
      QpackErrorCodes.ENCODER_STREAM_ERROR,
      QPACK_ENCODER_STREAM_ERROR,
    );
    this.name = "QpackEncoderStreamError";
  }
}

export class QpackDecoderStreamError extends QpackError {
  constructor(message: string) {
    super(
      message,
      QpackErrorCodes.DECODER_STREAM_ERROR,
      QPACK_DECODER_STREAM_ERROR,
    );
    this.name = "QpackDecoderStreamError";
  }
}

export class QpackDynamicTableError extends QpackError {
  constructor(message: string) {
    super(
      message,
      QpackErrorCodes.ENCODER_STREAM_ERROR,
      QPACK_ENCODER_STREAM_ERROR,
    );
    this.name = "QpackDynamicTableError";
  }
}

export class QpackNeedMoreDataError extends Error {
  constructor(message = "truncated QPACK input") {
    super(message);
    this.name = "QpackNeedMoreDataError";
  }
}
