// Package txmsg implements a zero-dependency transactional message and
// consumer retry engine on top of a pluggable persistent log abstraction.
//
// # Producer half-message workflow
//
// Producer.SendHalf durably appends a message to an internal invisible
// topic and returns a globally unique transaction identifier. The message
// stays invisible until a terminal instruction arrives:
//
//   - Producer.Commit persists a commit decision and then atomically
//     publishes the message to its target partition together with a
//     delivered marker, so crash recovery never duplicates delivery.
//   - Producer.Rollback appends a tombstone and discards the half message.
//
// When no instruction arrives within CheckTimeout, the state machine calls
// the registered TransactionChecker up to MaxCheckCount times with
// exponential back-off. A checker may answer Commit, Rollback or Unknown;
// Unknown simply schedules the next back-off. Exhausting the check budget
// rolls the transaction back automatically. Every terminal transition is
// serialized under one mutex, which makes concurrent or late-arriving
// Commit/Rollback/check decisions strictly idempotent and mutually exclusive.
//
// # Consumer retry workflow
//
// Consumer tracks per-partition offsets in the log itself. Ack commits the
// partition watermark when all earlier records are settled; Nack schedules a
// single-record redelivery after a configurable delay ladder. Once the
// attempt budget is exhausted the record is moved to the DLQ topic carrying
// its original topic, partition, offset, attempt count and failure reason,
// and the offset watermark is released.
//
// Both engines accept a Clock; tests use FakeClock to drive timeouts and
// ladder delays deterministically.
package txmsg
