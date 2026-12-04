package stream

import "errors"

// Sentinel errors returned by the engine. Callers can use errors.Is to match
// them regardless of the wrapping message.
var (
	// ErrStreamNotFound is returned when an operation targets a stream that
	// does not exist (and no MKSTREAM semantics were requested).
	ErrStreamNotFound = errors.New("stream: no such stream")

	// ErrGroupExists is returned when creating a group whose name is already
	// in use on the stream.
	ErrGroupExists = errors.New("stream: consumer group already exists")

	// ErrGroupNotFound is returned when an operation references an unknown
	// consumer group.
	ErrGroupNotFound = errors.New("stream: no such consumer group")

	// ErrConsumerNotFound is returned by operations that require an existing
	// consumer.
	ErrConsumerNotFound = errors.New("stream: no such consumer")

	// ErrInvalidID is returned for malformed or out-of-range stream IDs.
	ErrInvalidID = errors.New("stream: invalid stream ID")

	// ErrIDNotGreater mirrors the Redis error for an XADD ID that is equal to
	// or smaller than the stream top item.
	ErrIDNotGreater = errors.New("stream: XADD ID must be greater than the target stream top item")

	// ErrEntryNotFound is returned when a referenced entry does not exist in
	// the stream.
	ErrEntryNotFound = errors.New("stream: no such entry")

	// ErrConflict is returned when mutually exclusive options are combined
	// (for example IDLE and TIME in the same XCLAIM call).
	ErrConflict = errors.New("stream: conflicting options")
)
