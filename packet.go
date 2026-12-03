package homa

import "time"

// MessageID identifies a message within a receiver or sender.
type MessageID uint64

// PacketKind identifies the role of a Packet exchanged between Sender and
// Receiver.  A Packet carries only the fields relevant to its kind.
type PacketKind uint8

const (
	// KindData is a message data segment.  Offset/Length identify the byte
	// range, Data carries the bytes (when KeepData is enabled), and
	// MessageLength/UnscheduledOffset declare the message shape.
	KindData PacketKind = iota
	// KindGrant tells the sender that it may send the byte range
	// [Offset, Offset+Length) of the message.  Priority is the network
	// priority tier assigned by the receiver, with 0 being highest.
	KindGrant
	// KindResend asks the sender to retransmit [Offset, Offset+Length).
	KindResend
	// KindDone tells the sender that the receiver has reassembled the
	// entire message.
	KindDone
	// KindRevoke lowers the sender's grantedOffset to Offset.  It is sent
	// when the receiver reclaims unused grant credit from a stalled message.
	KindRevoke
)

// Packet is the wire representation exchanged between Sender and Receiver.
// The same struct is used in both directions; Kind selects which fields are
// meaningful.
type Packet struct {
	Kind      PacketKind
	MessageID MessageID

	// Offset and Length are used by data, grant, resend and revoke packets.
	// For a revoke packet, Offset is the new grantedOffset and Length is the
	// number of revoked bytes (informational).
	Offset uint64
	Length uint64

	// MessageLength and UnscheduledOffset are declared on every data packet.
	// MessageLength is the total message size.  UnscheduledOffset is the end
	// offset of the sender's unscheduled region.  Declaring it on the very
	// first packet prevents a lost packet from hiding the unscheduled
	// frontier, and lets the receiver start granting at the right offset.
	MessageLength     uint64
	UnscheduledOffset uint64

	// SentThrough is the highest offset the sender has emitted contiguously
	// (unscheduled plus granted scheduled data, not retransmissions).  It is
	// advisory: the receiver also uses UnscheduledOffset and grantedOffset to
	// bound its loss-detection horizon.
	SentThrough uint64

	// Unscheduled is true for the grant-free prefix of a message.
	Unscheduled bool

	// Retransmit marks a data packet emitted in response to a resend request.
	Retransmit bool

	// Priority is the receiver-assigned priority tier for grants and data.
	// Smaller values indicate higher priority.  Unscheduled data packets also
	// carry the message's current priority so a network priority queue can
	// preserve the receiver's ordering.
	Priority int

	// Data is the payload of a KindData packet.  A sender may omit it for
	// header-only simulations by setting Length instead.
	Data []byte
}

// Message is a completely reassembled incoming message.
type Message struct {
	ID         MessageID
	Length     uint64
	Data       []byte
	ReceivedAt time.Time
}

// MessageStatus is a snapshot of one receiver-side message.
type MessageStatus struct {
	ID                MessageID
	Length            uint64
	ReceivedBytes     uint64
	RemainingBytes    uint64
	UnscheduledOffset uint64
	SentThrough       uint64
	GrantedOffset     uint64
	OutstandingGrant  uint64
	Priority          int
	Suspended         bool
	Probe             bool
	Complete          bool
	CreatedAt         time.Time
	LastActivity      time.Time
}

// ReceiverStats aggregates receiver activity.  Stats values are monotonic
// counters except OutstandingGrantBytes, which is a live gauge.
type ReceiverStats struct {
	DataPackets           uint64
	DuplicateBytes        uint64
	MessagesStarted       uint64
	MessagesCompleted     uint64
	GrantsIssued          uint64
	GrantBytes            uint64
	ResendRequests        uint64
	ResendBytes           uint64
	BusyReclaims          uint64
	ReclaimedGrantBytes   uint64
	RevokedGrantBytes     uint64
	SuspendedNow          uint64
	OutstandingGrantBytes uint64
}

// SenderStats aggregates sender activity.
type SenderStats struct {
	MessagesAdded      uint64
	MessagesCompleted  uint64
	UnscheduledPackets uint64
	ScheduledPackets   uint64
	RetransmitPackets  uint64
	UnscheduledBytes   uint64
	ScheduledBytes     uint64
	RetransmitBytes    uint64
	GrantsReceived     uint64
	GrantBytes         uint64
	RevokesReceived    uint64
}
