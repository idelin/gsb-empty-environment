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
};
export class JetStreamError extends Error {
    code;
    statusCode;
    details;
    constructor(code, message, details, statusCode = 400) {
        super(message);
        this.name = "JetStreamError";
        this.code = code;
        this.statusCode = statusCode;
        this.details = details;
    }
}
export class JetStreamApiError extends JetStreamError {
    constructor(code, message, details, statusCode = 400) {
        super(code, message, details, statusCode);
        this.name = "JetStreamApiError";
    }
}
