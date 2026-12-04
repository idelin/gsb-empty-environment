// Package repqueue implements an embeddable replicated queue state machine
// with Single Active Consumer (SAC) failover, fair round-robin dispatch,
// deterministic compact snapshots and lowest-unacked-index safe log
// truncation. It uses only the Go standard library.
//
// Every state transition (enqueue, checkout/dispatch, ack/settle,
// return/nack and consumer online/offline) is replicated as a Command with a
// monotonic LogIndex and applied in log order. Two replicas that have applied
// the same log prefix therefore converge to byte-identical canonical
// snapshots, including queue order, the in-flight delivery table and
// DeliveryCount values.
package repqueue

import (
	"errors"
)

// Mode selects the consumer dispatch policy.
type Mode uint8

const (
	// SAC is the Single Active Consumer mode: only the earliest registered
	// online consumer receives dispatches. Every other registered consumer is
	// a hot standby and receives nothing until the active consumer is removed.
	SAC Mode = iota
	// RoundRobin is the fair competing-consumer mode: scheduler-driven
	// dispatches rotate across all registered online consumers in
	// registration order.
	RoundRobin
)

// Sentinel errors returned by the package.
var (
	ErrUnknownConsumer           = errors.New("repqueue: unknown consumer")
	ErrConsumerAlreadyRegistered = errors.New("repqueue: consumer already registered")
	ErrUnknownMessage            = errors.New("repqueue: unknown message")
	ErrNotInFlight               = errors.New("repqueue: message is not in flight")
	ErrConsumerMismatch          = errors.New("repqueue: message is held by another consumer")
	ErrNoConsumer                = errors.New("repqueue: no registered consumer")
	ErrSnapshotCorrupt           = errors.New("repqueue: corrupt or incompatible snapshot")
)

// Config configures a replicated queue kernel. The same Config must be used
// by every replica of a queue group.
type Config struct {
	// Mode selects SAC or RoundRobin scheduling. The zero value is SAC.
	Mode Mode
	// DeliveryLimit is the maximum delivery-attempt ordinal a message may
	// reach before a failed delivery is dead-lettered instead of requeued.
	// The dead-letter decision uses the strict rule DeliveryCount >
	// DeliveryLimit after the attempt that just failed; a non-positive value
	// disables the limit (messages are always requeued).
	DeliveryLimit int
}

func (c Config) normalized() Config {
	if c.Mode != SAC && c.Mode != RoundRobin {
		c.Mode = SAC
	}
	return c
}

// Message is a replicated queue message.
type Message struct {
	// ID is the stable, replicated message identifier.
	ID string
	// Body is the immutable message payload.
	Body []byte
	// Headers are optional string metadata; snapshot encoding is key-sorted.
	Headers map[string]string
	// EnqueueIndex is the LogIndex of the Enqueue command that introduced the
	// message. It is the stable raft offset occupied by the message.
	EnqueueIndex uint64
	// DeliveryCount is the number of checkout/dispatch attempts recorded for
	// the message. It is incremented by the Checkout command.
	DeliveryCount int
}

func (m Message) clone() Message {
	cp := m
	if m.Body != nil {
		cp.Body = append(make([]byte, 0, len(m.Body)), m.Body...)
	}
	if m.Headers != nil {
		cp.Headers = make(map[string]string, len(m.Headers))
		for key, value := range m.Headers {
			cp.Headers[key] = value
		}
	}
	return cp
}

// Delivery is an in-flight (unacknowledged) lease record.
type Delivery struct {
	MessageID     string
	ConsumerID    string
	CheckoutIndex uint64
	// Attempt is the Message.DeliveryCount value at dispatch time.
	Attempt int
}

// Consumer is a registered consumer. RegisterSeq is the monotonic
// registration order used by SAC election and RoundRobin rotation.
type Consumer struct {
	ID          string
	RegisterSeq uint64
	UpIndex     uint64
}

// DLQItem is a dead-lettered message held by the deterministic dead-letter
// delivery list.
type DLQItem struct {
	MessageID     string
	MovedIndex    uint64
	Reason        string
	DeliveryCount int
}

// CmdKind enumerates replicated state-machine command kinds.
type CmdKind uint8

const (
	CmdUnknown CmdKind = iota
	CmdEnqueue
	CmdCheckout
	CmdAck
	CmdReturn
	CmdConsumerUp
	CmdConsumerDown
)

// Command is the replicated state-machine command. Index is the monotonic
// LogIndex assigned by the log (1-based, never reused across compaction).
type Command struct {
	Index uint64
	Kind  CmdKind

	// MessageID identifies the message for Enqueue.
	MessageID string
	// Body/Headers are the Enqueue payload.
	Body    []byte
	Headers map[string]string

	// ConsumerID is the consumer affected by Checkout/Ack/Return/Up/Down.
	// An empty ConsumerID on Checkout asks the state machine scheduler to
	// choose the recipient according to Mode.
	ConsumerID string

	// Max bounds a Checkout batch. A non-positive value means "all currently
	// queued messages".
	Max int

	// MessageIDs lists the messages affected by Ack/Return.
	MessageIDs []string

	// Requeue selects the Return/Nack disposition: true re-enters the queue
	// head (subject to DeliveryLimit); false routes the messages straight to
	// the dead-letter list.
	Requeue bool
	// Reason is recorded on dead-letter items and counts.
	Reason string
}

func cloneStrings(in []string) []string {
	if in == nil {
		return nil
	}
	return append(make([]string, 0, len(in)), in...)
}

func cloneHeaders(in map[string]string) map[string]string {
	if in == nil {
		return nil
	}
	out := make(map[string]string, len(in))
	for key, value := range in {
		out[key] = value
	}
	return out
}

// DeliveredMessage pairs a returned message copy with its lease record.
type DeliveredMessage struct {
	Message  Message
	Delivery Delivery
}

// CheckoutResult is the deterministic result of a Checkout command.
type CheckoutResult struct {
	ConsumerID string
	Deliveries []DeliveredMessage
}

func cloneCheckoutResult(in *CheckoutResult) *CheckoutResult {
	if in == nil {
		return nil
	}
	out := &CheckoutResult{ConsumerID: in.ConsumerID}
	for _, item := range in.Deliveries {
		out.Deliveries = append(out.Deliveries, DeliveredMessage{
			Message:  item.Message.clone(),
			Delivery: item.Delivery,
		})
	}
	return out
}

// FailoverResult describes a consumer-down failover. RequeuedIDs are in the
// original dispatch relative order and were prepended to the queue head;
// DeadLettered lists messages that crossed DeliveryLimit (or were rejected).
type FailoverResult struct {
	ConsumerID   string
	RequeuedIDs  []string
	DeadLettered []DLQItem
	// NextActive is the new SAC active consumer after removal ("" if none).
	NextActive string
}

func cloneFailoverResult(in *FailoverResult) *FailoverResult {
	if in == nil {
		return nil
	}
	out := &FailoverResult{
		ConsumerID:  in.ConsumerID,
		RequeuedIDs: cloneStrings(in.RequeuedIDs),
		NextActive:  in.NextActive,
	}
	out.DeadLettered = append([]DLQItem(nil), in.DeadLettered...)
	return out
}

// ReturnResult describes an explicit Return/Nack application.
type ReturnResult struct {
	RequeuedIDs  []string
	DeadLettered []DLQItem
}

func cloneReturnResult(in *ReturnResult) *ReturnResult {
	if in == nil {
		return nil
	}
	return &ReturnResult{
		RequeuedIDs:  cloneStrings(in.RequeuedIDs),
		DeadLettered: append([]DLQItem(nil), in.DeadLettered...),
	}
}

// ApplyResult is the result of applying one Command to a State.
type ApplyResult struct {
	Kind     CmdKind
	Checkout *CheckoutResult
	Failover *FailoverResult
	Return   *ReturnResult
}
