package jetstream

import "errors"

var (
	// ErrStreamClosed is returned when a stream or consumer has been closed.
	ErrStreamClosed = errors.New("jetstream: stream is closed")
	// ErrConsumerClosed is returned when a consumer has been closed.
	ErrConsumerClosed = errors.New("jetstream: consumer is closed")
	// ErrNotFound is returned when a stream sequence does not exist.
	ErrNotFound = errors.New("jetstream: message not found")
	// ErrAckNotFound is returned when an acknowledgement refers to a consumer
	// sequence that is not currently in flight.
	ErrAckNotFound = errors.New("jetstream: consumer sequence is not in flight")
	// ErrInvalidSubject is returned for a malformed subject or filter.
	ErrInvalidSubject = errors.New("jetstream: invalid subject")
	// ErrInvalidConfig is returned for an invalid stream or consumer config.
	ErrInvalidConfig = errors.New("jetstream: invalid config")
	// ErrDuplicateConsumer is returned when a consumer name is already in use.
	ErrDuplicateConsumer = errors.New("jetstream: consumer already exists")
	// ErrMaxMsgSize is returned when a published message exceeds MaxMsgSize.
	ErrMaxMsgSize = errors.New("jetstream: message exceeds maximum size")
	// ErrDiscardNew is returned by a stream using DiscardNew when a publish
	// would exceed a message or byte limit.
	ErrDiscardNew = errors.New("jetstream: stream limit reached with DiscardNew")
)
