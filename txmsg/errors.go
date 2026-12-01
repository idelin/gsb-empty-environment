package txmsg

import "errors"

// Sentinel errors returned by the transaction engine.
var (
	// ErrInvalidConfig is returned when a required configuration value is
	// missing or outside its valid range.
	ErrInvalidConfig = errors.New("txmsg: invalid configuration")

	// ErrInvalidMessage is returned when an outbound message is malformed, for
	// example when its target topic is empty.
	ErrInvalidMessage = errors.New("txmsg: invalid message")

	// ErrUnknownTransaction is returned when an operation references a
	// transaction identifier that the producer has never prepared.
	ErrUnknownTransaction = errors.New("txmsg: unknown transaction")

	// ErrTransactionCommitted is returned when a rollback (or a conflicting
	// terminal transition) is requested for an already committed transaction.
	ErrTransactionCommitted = errors.New("txmsg: transaction already committed")

	// ErrTransactionRolledBack is returned when a commit (or a conflicting
	// terminal transition) is requested for an already rolled-back transaction.
	ErrTransactionRolledBack = errors.New("txmsg: transaction already rolled back")

	// ErrClosed is returned when an operation is attempted on a closed
	// producer or consumer.
	ErrClosed = errors.New("txmsg: engine closed")

	// ErrCorruptDLQRecord is returned when a dead-letter record cannot be
	// parsed back into its provenance metadata.
	ErrCorruptDLQRecord = errors.New("txmsg: corrupt DLQ record")

	// ErrNotInFlight is returned when Ack or Nack target a delivery that is
	// unknown to the consumer or is not currently handed out.
	ErrNotInFlight = errors.New("txmsg: delivery not in flight")
)
