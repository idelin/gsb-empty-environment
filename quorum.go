// Package quorum implements consumer scheduling and dead-letter state
// transitions for replicated, quorum-backed message queues.
//
// The package is deliberately self-contained. It stores messages in memory,
// but models the ordering, retry, dead-letter, and at-least-once confirmation
// rules expected from a replicated queue service.
package quorum

import (
	"errors"
	"time"
)

// Index is the immutable position assigned by the queue's replicated log.
// Requeued messages retain their original index. New messages, including
// dead-lettered copies, receive a fresh monotonically increasing index.
type Index uint64

// DeliveryTag identifies one delivery to one consumer. A tag remains valid
// until the delivery is acknowledged, rejected, or rolled back.
type DeliveryTag uint64

// OverflowPolicy controls what happens when a queue reaches max-length or
// max-length-bytes.
type OverflowPolicy string

const (
	// OverflowDropHead dead-letters the oldest ready message. In-flight
	// messages are never selected for eviction.
	OverflowDropHead OverflowPolicy = "drop-head"
	// OverflowRejectPublish rejects a new publish with ErrQueueFull.
	OverflowRejectPublish OverflowPolicy = "reject-publish"
)

// DeadLetterConfirmation controls when a dead-letter transaction is made
// visible in its target queue and its source message is removed.
type DeadLetterConfirmation string

const (
	// DeadLetterConfirmAuto commits a dead-letter transaction synchronously.
	// It is the default.
	DeadLetterConfirmAuto DeadLetterConfirmation = "auto"
	// DeadLetterConfirmManual leaves the target messages staged and the source
	// message pending until ConfirmDeadLetter is called. This models a crash
	// boundary between writing the dead-letter target and deleting the source.
	DeadLetterConfirmManual DeadLetterConfirmation = "manual"
)

// DeathReason is the canonical reason recorded in an x-death entry.
type DeathReason string

const (
	ReasonRejected      DeathReason = "rejected"
	ReasonDeliveryLimit DeathReason = "delivery_limit"
	ReasonExpired       DeathReason = "expired"
	ReasonMaxLength     DeathReason = "maxlen"
)

// Death is one entry in the canonical x-death history header.
type Death struct {
	Queue       string      `json:"queue"`
	Reason      DeathReason `json:"reason"`
	Count       uint64      `json:"count"`
	Time        time.Time   `json:"time"`
	Exchange    string      `json:"exchange,omitempty"`
	RoutingKeys []string    `json:"routing-keys,omitempty"`
}

// Headers contains application headers. The canonical x-death header is kept
// in sync with Message.XDeath.
type Headers map[string]any

// Message is the queue's unit of work. Index and DeliveryCount are assigned
// by the queue. SizeBytes overrides len(Body) for max-length-bytes accounting
// when positive.
type Message struct {
	ID            string        `json:"id,omitempty"`
	Index         Index         `json:"index"`
	Body          []byte        `json:"body,omitempty"`
	Headers       Headers       `json:"headers,omitempty"`
	DeliveryCount int           `json:"delivery_count"`
	TTL           time.Duration `json:"ttl,omitempty"`
	ExpiresAt     time.Time     `json:"expires_at,omitempty"`
	SizeBytes     int64         `json:"size_bytes,omitempty"`
	XDeath        []Death       `json:"x-death,omitempty"`
	RoutingKey    string        `json:"routing_key,omitempty"`
}

// QueueConfig configures a queue and its overflow/dead-letter behavior.
//
// DeliveryLimit uses the strict rule delivery_count > delivery_limit. A zero
// DeliveryLimit means unlimited retries. MaxLength and MaxLengthBytes use zero
// for unlimited. Max-length accounting applies to ready messages; in-flight
// messages never count against the limit and are never evicted.
type QueueConfig struct {
	Name                   string
	SAC                    bool
	DeliveryLimit          int
	MaxLength              int
	MaxLengthBytes         int64
	Overflow               OverflowPolicy
	DeadLetterExchange     string
	DeadLetterRoutingKey   string
	MessageTTL             time.Duration
	DeadLetterConfirmation DeadLetterConfirmation
	// Now injects a clock. It is primarily useful for deterministic TTL
	// tests. A nil clock uses time.Now.
	Now func() time.Time
}

// ConsumerConfig describes a consumer registration.
//
// Prefetch is the maximum number of unacknowledged deliveries. Zero or a
// negative value means unlimited, matching AMQP prefetch semantics.
type ConsumerConfig struct {
	ID       string
	Priority int
	Prefetch int
}

// ConsumerInfo is an immutable view of a registered consumer.
type ConsumerInfo struct {
	ID          string `json:"id"`
	Priority    int    `json:"priority"`
	Prefetch    int    `json:"prefetch"`
	RegisterSeq uint64 `json:"register_seq"`
	Unacked     int    `json:"unacked"`
	Active      bool   `json:"active"`
}

// Delivery is a message handed to a consumer. Tag is scoped to the consumer
// and queue; ConsumerID is included so Ack/Nack calls are unambiguous.
type Delivery struct {
	ConsumerID string      `json:"consumer_id"`
	Tag        DeliveryTag `json:"tag"`
	Message    Message     `json:"message"`
}

// AckResult reports messages removed by Ack.
type AckResult struct {
	Acked []Message `json:"acked,omitempty"`
}

// NackResult reports the disposition of Nack/Reject.
type NackResult struct {
	Requeued     []Message           `json:"requeued,omitempty"`
	DeadLettered []DeadLetterReceipt `json:"dead_lettered,omitempty"`
	Dropped      []Message           `json:"dropped,omitempty"`
}

// RollbackResult reports messages recovered after a consumer disconnects.
type RollbackResult struct {
	Requeued     []Message           `json:"requeued,omitempty"`
	DeadLettered []DeadLetterReceipt `json:"dead_lettered,omitempty"`
	Dropped      []Message           `json:"dropped,omitempty"`
}

// DeadLetterReceipt identifies a dead-letter transaction. In manual
// confirmation mode, Committed is false until ConfirmDeadLetter succeeds.
type DeadLetterReceipt struct {
	ID           string      `json:"id"`
	SourceQueue  string      `json:"source_queue"`
	TargetQueues []string    `json:"target_queues,omitempty"`
	Reason       DeathReason `json:"reason"`
	Message      Message     `json:"message"`
	Dropped      bool        `json:"dropped"`
	Committed    bool        `json:"committed"`
}

// PendingDeadLetter is the recoverable source-side state of an uncommitted
// dead-letter transaction.
type PendingDeadLetter struct {
	ID           string      `json:"id"`
	SourceQueue  string      `json:"source_queue"`
	TargetQueues []string    `json:"target_queues,omitempty"`
	Reason       DeathReason `json:"reason"`
	Message      Message     `json:"message"`
	CreatedAt    time.Time   `json:"created_at"`
}

// MessageState is the state of a resident message.
type MessageState string

const (
	StateReady             MessageState = "ready"
	StateInFlight          MessageState = "inflight"
	StatePendingDeadLetter MessageState = "pending-dead-letter"
)

// SnapshotMessage combines a message with its queue state.
type SnapshotMessage struct {
	Message     Message      `json:"message"`
	State       MessageState `json:"state"`
	DeliveryTag DeliveryTag  `json:"delivery_tag,omitempty"`
	ConsumerID  string       `json:"consumer_id,omitempty"`
}

// QueueSnapshot is a consistent point-in-time view of a queue.
type QueueSnapshot struct {
	Name               string            `json:"name"`
	SAC                bool              `json:"sac"`
	Ready              int               `json:"ready"`
	InFlight           int               `json:"inflight"`
	PendingDeadLetters int               `json:"pending_dead_letters"`
	ReadyBytes         int64             `json:"ready_bytes"`
	LastIndex          Index             `json:"last_index"`
	ActiveConsumerID   string            `json:"active_consumer_id,omitempty"`
	Consumers          []ConsumerInfo    `json:"consumers,omitempty"`
	Messages           []SnapshotMessage `json:"messages,omitempty"`
}

// PublishReceipt reports a broker-level publish.
type PublishReceipt struct {
	Queue        string              `json:"queue"`
	Message      Message             `json:"message"`
	DeadLettered []DeadLetterReceipt `json:"dead_lettered,omitempty"`
}

var (
	ErrQueueExists          = errors.New("quorum: queue already exists")
	ErrQueueNotFound        = errors.New("quorum: queue not found")
	ErrQueueFull            = errors.New("quorum: queue full")
	ErrExchangeExists       = errors.New("quorum: exchange already exists")
	ErrExchangeNotFound     = errors.New("quorum: exchange not found")
	ErrConsumerExists       = errors.New("quorum: consumer already exists")
	ErrConsumerNotFound     = errors.New("quorum: consumer not found")
	ErrDeliveryTagNotFound  = errors.New("quorum: delivery tag not found")
	ErrDeadLetterTxNotFound = errors.New("quorum: dead-letter transaction not found")
	ErrInvalidConfig        = errors.New("quorum: invalid configuration")
)
