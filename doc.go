// Package jetstream implements an in-memory NATS JetStream-style stream and
// pull-consumer state machine with no external dependencies.
//
// Streams retain messages by sequence, support NATS subject filters using "*"
// and ">", and expose limit-, interest-, and work-queue retention. Consumers
// maintain independent consumer sequences, an in-flight acknowledgement table,
// MaxAckPending credit, MaxDeliver enforcement, and per-attempt BackOff
// scheduling. Ordered consumers detect stream truncation and consumer sequence
// gaps and rebuild their cursor from the last completed stream sequence.
//
// A Clock can be injected through NewStreamWithClock. FakeClock makes AckWait,
// BackOff, and pull-expiry behavior fully deterministic.
package jetstream
