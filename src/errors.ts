export type JetStreamErrorCode =
  | "INVALID_CONFIG"
  | "INVALID_SUBJECT"
  | "STREAM_EXISTS"
  | "STREAM_NOT_FOUND"
  | "CONSUMER_EXISTS"
  | "CONSUMER_NOT_FOUND"
  | "WORKQUEUE_FILTER_OVERLAP"
  | "SUBJECT_NOT_MATCHED"
  | "EXPECTED_LAST_SEQ_MISMATCH"
  | "EXPECTED_LAST_SUBJECT_SEQ_MISMATCH"
  | "EXPECTED_LAST_MSG_ID_MISMATCH"
  | "EXPECTED_STREAM_MISMATCH"
  | "MAX_MSGS_EXCEEDED"
  | "MAX_BYTES_EXCEEDED"
  | "MAX_MSGS_PER_SUBJECT_EXCEEDED"
  | "MESSAGE_TOO_LARGE"
  | "MAX_WAITING_EXCEEDED"
  | "CONSUMER_PAUSED"
  | "INVALID_ACK";

export const ErrorCode = {
  InvalidConfig: "INVALID_CONFIG",
  InvalidSubject: "INVALID_SUBJECT",
  StreamExists: "STREAM_EXISTS",
  StreamNotFound: "STREAM_NOT_FOUND",
  ConsumerExists: "CONSUMER_EXISTS",
  ConsumerNotFound: "CONSUMER_NOT_FOUND",
  WorkQueueFilterOverlap: "WORKQUEUE_FILTER_OVERLAP",
  SubjectNotMatched: "SUBJECT_NOT_MATCHED",
  ExpectedLastSeqMismatch: "EXPECTED_LAST_SEQ_MISMATCH",
  ExpectedLastSubjectSeqMismatch: "EXPECTED_LAST_SUBJECT_SEQ_MISMATCH",
  ExpectedLastMsgIdMismatch: "EXPECTED_LAST_MSG_ID_MISMATCH",
  ExpectedStreamMismatch: "EXPECTED_STREAM_MISMATCH",
  MaxMsgsExceeded: "MAX_MSGS_EXCEEDED",
  MaxBytesExceeded: "MAX_BYTES_EXCEEDED",
  MaxMsgsPerSubjectExceeded: "MAX_MSGS_PER_SUBJECT_EXCEEDED",
  MessageTooLarge: "MESSAGE_TOO_LARGE",
  MaxWaitingExceeded: "MAX_WAITING_EXCEEDED",
  ConsumerPaused: "CONSUMER_PAUSED",
  InvalidAck: "INVALID_ACK",
} as const;

export class JetStreamError extends Error {
  readonly code: JetStreamErrorCode;
  readonly statusCode: number;
  readonly details?: Record<string, unknown>;

  constructor(
    code: JetStreamErrorCode,
    message: string,
    details?: Record<string, unknown>,
    statusCode = 400,
  ) {
    super(message);
    this.name = "JetStreamError";
    this.code = code;
    this.statusCode = statusCode;
    this.details = details;
  }
}

export class JetStreamApiError extends JetStreamError {
  constructor(
    code: JetStreamErrorCode,
    message: string,
    details?: Record<string, unknown>,
    statusCode = 400,
  ) {
    super(code, message, details, statusCode);
    this.name = "JetStreamApiError";
  }
}
