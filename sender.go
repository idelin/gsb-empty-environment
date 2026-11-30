package qos2

import (
	"fmt"
	"sort"
	"sync"
)

// OutboundState is the state of one outbound QoS 1/2 message.
type OutboundState uint8

const (
	// OutboundQueued means the message has not consumed a Packet Identifier or
	// a Receive Maximum slot yet.
	OutboundQueued OutboundState = iota
	// OutboundAwaitingPUBACK is a QoS 1 PUBLISH awaiting PUBACK.
	OutboundAwaitingPUBACK
	// OutboundAwaitingPUBREC is a QoS 2 PUBLISH awaiting PUBREC.
	OutboundAwaitingPUBREC
	// OutboundAwaitingPUBCOMP means a successful PUBREC was received and
	// PUBREL was sent. The packet still occupies a Receive Maximum slot until
	// PUBCOMP arrives.
	OutboundAwaitingPUBCOMP

	// Short aliases.
	StateQueued          = OutboundQueued
	StateAwaitingPUBACK  = OutboundAwaitingPUBACK
	StateAwaitingPUBREC  = OutboundAwaitingPUBREC
	StateAwaitingPUBCOMP = OutboundAwaitingPUBCOMP
)

func (s OutboundState) String() string {
	switch s {
	case OutboundQueued:
		return "queued"
	case OutboundAwaitingPUBACK:
		return "awaiting PUBACK"
	case OutboundAwaitingPUBREC:
		return "awaiting PUBREC"
	case OutboundAwaitingPUBCOMP:
		return "awaiting PUBCOMP"
	default:
		return "invalid outbound state"
	}
}

type outboundMessage struct {
	id     uint16
	msg    Message
	state  OutboundState
	seq    uint64
	pubrec ReasonCode
}

// OutboundRecord is an inspection and persistence view of one in-flight
// message.
type OutboundRecord struct {
	PacketID         uint16        `json:"packet_id"`
	Message          Message       `json:"message"`
	State            OutboundState `json:"state"`
	Sequence         uint64        `json:"sequence"`
	PUBRECReasonCode ReasonCode    `json:"pubrec_reason_code,omitempty"`
}

// SenderState is the serialisable sender half of an MQTT session.
type SenderState struct {
	ReceiveMaximum uint16           `json:"receive_maximum"`
	NextPacketID   uint16           `json:"next_packet_id"`
	SendSequence   uint64           `json:"send_sequence"`
	InFlight       []OutboundRecord `json:"in_flight,omitempty"`
	Queue          []Message        `json:"queue,omitempty"`
	// Connected records the state at snapshot time. It is informational only:
	// Restore always creates a disconnected sender.
	Connected bool `json:"connected"`
}

// Sender implements the outbound half of QoS 1/2. It owns the Packet
// Identifier pool, the peer's Receive Maximum window and the pending queue.
//
// Invariant: the number of QoS 1/2 messages in OutboundAwaitingPUBACK,
// OutboundAwaitingPUBREC or OutboundAwaitingPUBCOMP never exceeds the peer's
// Receive Maximum.
type Sender struct {
	mu sync.Mutex

	ids      *PacketIDPool
	inFlight map[uint16]*outboundMessage
	queue    []*outboundMessage

	receiveMaximum uint16
	connected      bool
	sequence       uint64
}

// NewSender creates a sender. The optional peer Receive Maximum defaults to
// 65535. A sender starts in the connected state; call Disconnect to model a
// broken network connection.
func NewSender(peerReceiveMaximum ...uint16) *Sender {
	rm := DefaultReceiveMaximum
	if len(peerReceiveMaximum) > 0 && peerReceiveMaximum[0] != 0 {
		rm = peerReceiveMaximum[0]
	}
	return &Sender{
		ids:            NewPacketIDPool(),
		inFlight:       make(map[uint16]*outboundMessage),
		receiveMaximum: rm,
		connected:      true,
	}
}

// Publish queues an application message and sends as much of the queue as the
// Receive Maximum permits. The returned Packet Identifier is non-zero only if
// this particular message was sent immediately. Messages queued behind a full
// window receive their identifier when they are eventually transmitted, which
// is visible in the PUBLISH packet emitted by the call that frees the slot.
func (s *Sender) Publish(msg Message) (uint16, []Packet, error) {
	if !msg.QoS.valid() {
		return 0, nil, ErrInvalidQoS
	}
	s.mu.Lock()
	defer s.mu.Unlock()

	item := &outboundMessage{msg: cloneMessage(msg), state: OutboundQueued}
	s.queue = append(s.queue, item)
	out := s.pumpLocked()
	return item.id, out, nil
}

// Connect marks the transport connected. With cleanStart=true all old sender
// session state, including the pending queue, is discarded. With
// cleanStart=false in-flight messages are retransmitted in their original send
// order before any newly queued message is transmitted: PUBLISH with DUP=1 for
// messages that have not received PUBREC, and PUBREL for messages that have.
func (s *Sender) Connect(cleanStart bool, peerReceiveMaximum uint16) []Packet {
	s.mu.Lock()
	defer s.mu.Unlock()

	s.receiveMaximum = normalizeReceiveMaximum(peerReceiveMaximum)
	if cleanStart {
		s.resetLocked()
		s.connected = true
		return nil
	}

	s.connected = true
	out := s.retransmitLocked()
	out = append(out, s.pumpLocked()...)
	return out
}

// Disconnect marks the transport disconnected. Session state is retained.
func (s *Sender) Disconnect() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.connected = false
}

// SetReceiveMaximum updates the peer's Receive Maximum. Increasing the window
// immediately releases queued messages. Zero is rejected because MQTT 5.0
// defines zero as a protocol error.
func (s *Sender) SetReceiveMaximum(peerReceiveMaximum uint16) ([]Packet, error) {
	if peerReceiveMaximum == 0 {
		return nil, ErrInvalidReceiveMaximum
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.receiveMaximum = peerReceiveMaximum
	return s.pumpLocked(), nil
}

// OnPUBACK completes a QoS 1 delivery. PUBACK reason codes, including failure
// codes, are terminal.
func (s *Sender) OnPUBACK(p Packet) ([]Packet, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if p.PacketID == 0 {
		return nil, ErrInvalidPacketID
	}
	item, ok := s.inFlight[p.PacketID]
	if !ok {
		// Duplicate terminal acknowledgement after state was released.
		return nil, nil
	}
	if item.state != OutboundAwaitingPUBACK {
		return nil, ErrInvalidOutboundState
	}
	s.finishLocked(p.PacketID)
	return s.pumpLocked(), nil
}

// OnPUBREC moves a QoS 2 delivery to the release phase or terminates it.
//
//   - reason < 0x80: latch OutboundAwaitingPUBCOMP and emit PUBREL.
//   - reason >= 0x80: terminate immediately, release the Packet Identifier and
//     Receive Maximum slot, and do not emit PUBREL.
//
// A duplicate successful PUBREC while awaiting PUBCOMP re-emits PUBREL without
// releasing the slot. A successful PUBREC for an unknown identifier is answered
// with PUBREL(0x92) so a stale peer can clear its state. An error PUBREC for an
// unknown identifier is ignored and never produces PUBREL.
func (s *Sender) OnPUBREC(p Packet) ([]Packet, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if p.PacketID == 0 {
		return nil, ErrInvalidPacketID
	}

	item, ok := s.inFlight[p.PacketID]
	if !ok {
		if p.ReasonCode.IsSuccess() {
			return []Packet{NewAckPacket(PUBREL, p.PacketID, ReasonPacketIdentifierNotFound)}, nil
		}
		return nil, nil
	}
	if item.state != OutboundAwaitingPUBREC && item.state != OutboundAwaitingPUBCOMP {
		return nil, ErrInvalidOutboundState
	}

	if p.ReasonCode.IsError() {
		s.finishLocked(p.PacketID)
		return s.pumpLocked(), nil
	}

	switch item.state {
	case OutboundAwaitingPUBREC:
		item.state = OutboundAwaitingPUBCOMP
		item.pubrec = p.ReasonCode
		return []Packet{NewAckPacket(PUBREL, p.PacketID, ReasonSuccess)}, nil
	case OutboundAwaitingPUBCOMP:
		return []Packet{NewAckPacket(PUBREL, p.PacketID, ReasonSuccess)}, nil
	default:
		return nil, ErrInvalidOutboundState
	}
}

// OnPUBCOMP completes a QoS 2 delivery and releases its window slot. PUBCOMP
// for an already-released identifier is treated as a duplicate and ignored.
func (s *Sender) OnPUBCOMP(p Packet) ([]Packet, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if p.PacketID == 0 {
		return nil, ErrInvalidPacketID
	}
	item, ok := s.inFlight[p.PacketID]
	if !ok {
		return nil, nil
	}
	if item.state != OutboundAwaitingPUBCOMP {
		return nil, ErrInvalidOutboundState
	}
	s.finishLocked(p.PacketID)
	return s.pumpLocked(), nil
}

// InFlightCount returns the number of QoS 1/2 messages occupying the peer's
// Receive Maximum window.
func (s *Sender) InFlightCount() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.inFlight)
}

// QueuedCount returns the number of messages waiting for a window slot.
func (s *Sender) QueuedCount() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.queue)
}

// ReceiveMaximum returns the peer's current Receive Maximum.
func (s *Sender) ReceiveMaximum() uint16 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.receiveMaximum
}

// AvailableWindow returns the number of additional QoS 1/2 messages that may
// be sent without exceeding the peer's Receive Maximum.
func (s *Sender) AvailableWindow() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	room := int(s.receiveMaximum) - len(s.inFlight)
	if room < 0 {
		return 0
	}
	return room
}

// Connected reports the transport state.
func (s *Sender) Connected() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.connected
}

// State returns the state of an in-flight Packet Identifier.
func (s *Sender) State(packetID uint16) (OutboundState, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	item, ok := s.inFlight[packetID]
	if !ok {
		return OutboundQueued, false
	}
	return item.state, true
}

// InFlight returns the in-flight messages ordered by their original send
// sequence.
func (s *Sender) InFlight() []OutboundRecord {
	s.mu.Lock()
	defer s.mu.Unlock()
	records := make([]OutboundRecord, 0, len(s.inFlight))
	for _, item := range s.inFlight {
		records = append(records, outboundRecord(item))
	}
	sort.Slice(records, func(i, j int) bool { return records[i].Sequence < records[j].Sequence })
	return records
}

// QueuedMessages returns queued application messages in FIFO order.
func (s *Sender) QueuedMessages() []Message {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]Message, len(s.queue))
	for i, item := range s.queue {
		out[i] = cloneMessage(item.msg)
	}
	return out
}

// PacketIDPool exposes the sender's identifier pool.
func (s *Sender) PacketIDPool() *PacketIDPool { return s.ids }

// Snapshot returns a stable copy of the sender state.
func (s *Sender) Snapshot() SenderState {
	s.mu.Lock()
	defer s.mu.Unlock()

	state := SenderState{
		ReceiveMaximum: s.receiveMaximum,
		NextPacketID:   s.ids.Next(),
		SendSequence:   s.sequence,
		InFlight:       make([]OutboundRecord, 0, len(s.inFlight)),
		Queue:          make([]Message, len(s.queue)),
		Connected:      s.connected,
	}
	for _, item := range s.inFlight {
		state.InFlight = append(state.InFlight, outboundRecord(item))
	}
	sort.Slice(state.InFlight, func(i, j int) bool {
		return state.InFlight[i].Sequence < state.InFlight[j].Sequence
	})
	for i, item := range s.queue {
		state.Queue[i] = cloneMessage(item.msg)
	}
	return state
}

// Restore replaces the sender with persisted state. It validates the complete
// snapshot before making any change.
func (s *Sender) Restore(state SenderState) error {
	rm := state.ReceiveMaximum
	if rm == 0 {
		rm = DefaultReceiveMaximum
	}
	next := state.NextPacketID
	if next == 0 {
		next = MinPacketID
	}

	inFlight := make(map[uint16]*outboundMessage, len(state.InFlight))
	used := make([]uint16, 0, len(state.InFlight))
	sequence := state.SendSequence
	for i, record := range state.InFlight {
		if record.PacketID == 0 {
			return fmt.Errorf("%w: zero packet identifier", ErrInvalidSnapshot)
		}
		if _, duplicate := inFlight[record.PacketID]; duplicate {
			return fmt.Errorf("%w: duplicate packet identifier %d", ErrInvalidSnapshot, record.PacketID)
		}
		if !record.Message.QoS.valid() || record.Message.QoS == QoS0 {
			return fmt.Errorf("%w: invalid in-flight QoS", ErrInvalidSnapshot)
		}
		if record.State != OutboundAwaitingPUBACK &&
			record.State != OutboundAwaitingPUBREC &&
			record.State != OutboundAwaitingPUBCOMP {
			return fmt.Errorf("%w: invalid in-flight state", ErrInvalidSnapshot)
		}
		if (record.Message.QoS == QoS1) != (record.State == OutboundAwaitingPUBACK) {
			return fmt.Errorf("%w: state does not match QoS", ErrInvalidSnapshot)
		}
		seq := record.Sequence
		if seq == 0 {
			seq = uint64(i + 1)
		}
		if seq > sequence {
			sequence = seq
		}
		inFlight[record.PacketID] = &outboundMessage{
			id:     record.PacketID,
			msg:    cloneMessage(record.Message),
			state:  record.State,
			seq:    seq,
			pubrec: record.PUBRECReasonCode,
		}
		used = append(used, record.PacketID)
	}

	queue := make([]*outboundMessage, 0, len(state.Queue))
	for _, msg := range state.Queue {
		if !msg.QoS.valid() {
			return fmt.Errorf("%w: invalid queued QoS", ErrInvalidSnapshot)
		}
		queue = append(queue, &outboundMessage{msg: cloneMessage(msg), state: OutboundQueued})
	}

	pool := NewPacketIDPool()
	if err := pool.Restore(PacketIDPoolState{Next: next, InUse: used}); err != nil {
		return err
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	s.ids = pool
	s.inFlight = inFlight
	s.queue = queue
	s.receiveMaximum = rm
	s.sequence = sequence
	// A network connection is not part of persistent session state. Force a
	// disconnect so the caller must issue Connect(first, rm) and get the
	// required in-order retransmissions before new PUBLISH packets can flow.
	s.connected = false
	return nil
}

// Reset clears all sender session state and leaves the transport connected.
func (s *Sender) Reset() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.resetLocked()
	s.connected = true
}

func (s *Sender) resetLocked() {
	s.ids.Reset()
	s.inFlight = make(map[uint16]*outboundMessage)
	s.queue = nil
	s.sequence = 0
}

func (s *Sender) finishLocked(packetID uint16) {
	delete(s.inFlight, packetID)
	s.ids.Release(packetID)
}

func (s *Sender) pumpLocked() []Packet {
	if !s.connected {
		return nil
	}
	var out []Packet
	for len(s.queue) > 0 {
		item := s.queue[0]
		if item.msg.QoS != QoS0 && len(s.inFlight) >= int(s.receiveMaximum) {
			break
		}
		if item.msg.QoS == QoS0 {
			s.queue = s.queue[1:]
			s.sequence++
			item.seq = s.sequence
			out = append(out, NewPublishPacket(0, item.msg, false))
			continue
		}

		id, err := s.ids.Acquire()
		if err != nil {
			break
		}
		s.queue = s.queue[1:]
		s.sequence++
		item.id = id
		item.seq = s.sequence
		if item.msg.QoS == QoS1 {
			item.state = OutboundAwaitingPUBACK
		} else {
			item.state = OutboundAwaitingPUBREC
		}
		s.inFlight[id] = item
		out = append(out, NewPublishPacket(id, item.msg, false))
	}
	return out
}

func (s *Sender) retransmitLocked() []Packet {
	items := make([]*outboundMessage, 0, len(s.inFlight))
	for _, item := range s.inFlight {
		items = append(items, item)
	}
	sort.Slice(items, func(i, j int) bool { return items[i].seq < items[j].seq })

	out := make([]Packet, 0, len(items))
	for _, item := range items {
		switch item.state {
		case OutboundAwaitingPUBREC, OutboundAwaitingPUBACK:
			out = append(out, NewPublishPacket(item.id, item.msg, true))
		case OutboundAwaitingPUBCOMP:
			out = append(out, NewAckPacket(PUBREL, item.id, ReasonSuccess))
		}
	}
	return out
}

func outboundRecord(item *outboundMessage) OutboundRecord {
	return OutboundRecord{
		PacketID:         item.id,
		Message:          cloneMessage(item.msg),
		State:            item.state,
		Sequence:         item.seq,
		PUBRECReasonCode: item.pubrec,
	}
}

func normalizeReceiveMaximum(rm uint16) uint16 {
	if rm == 0 {
		return DefaultReceiveMaximum
	}
	return rm
}
