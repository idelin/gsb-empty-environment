package broker

import "errors"

// Protocol-level errors returned by the package. Their Error strings are the
// stable symbolic names used by Kafka-compatible clients.
var (
	ErrProducerFenced           = errors.New("PRODUCER_FENCED")
	ErrOutOfOrderSequenceNumber = errors.New("OUT_OF_ORDER_SEQUENCE_NUMBER")
	ErrDuplicateSequenceNumber  = errors.New("DUPLICATE_SEQUENCE_NUMBER")
	ErrInvalidArgument          = errors.New("INVALID_ARGUMENT")
	ErrInvalidStateTransition   = errors.New("INVALID_STATE_TRANSITION")
	ErrTransactionNotFound      = errors.New("TRANSACTION_NOT_FOUND")
	ErrTransactionConflict      = errors.New("TRANSACTION_CONFLICT")
	ErrPartitionExists          = errors.New("PARTITION_EXISTS")
	ErrPartitionNotFound        = errors.New("PARTITION_NOT_FOUND")
)
