package qos2

import (
	"fmt"
	"sync"
)

type inboundMessage struct {
	id  uint16
	msg Message
	seq uint64
}

// InboundRecord is an inspection and persistence view of a QoS 2 PUBLISH that
// has been delivered to the application and is latched until PUBREL.
type InboundRecord struct {
	PacketID uint16  `json:"packet_id"`
	Message  Message `json:"message"`
	Sequence uint64  `json:"sequence"`
}

// ReceiverState is the serialisable receiver half of an MQTT session.
type ReceiverState struct {
	ReceiveMaximum uint16          `json:"receive_maximum"`
	Pending        []InboundRecord `json:"pending,omitempty"`
	Sequence       uint64          `json:"sequence"`
	// Connected records the state at snapshot time. It is informational only:
	// Restore always creates a disconnected receiver.
	Connected bool `json:"connected"`
}

// Receiver implements the inbound half of QoS 0/1/2 handling. For QoS 2 it
// delivers the application message once, latches the Packet Identifier, and
// keeps the identifier and inbound Receive Maximum slot until PUBREL.
type Receiver struct {
	mu sync.Mutex

	pending map[uint16]*inboundMessage
	order   []uint16

	receiveMaximum uint16
	sequence       uint64
	connected      bool
}

// NewReceiver creates a receiver. The optional local Receive Maximum defaults
// to 65535. A receiver starts connected; call Disconnect to model a broken
// network connection.
func NewReceiver(receiveMaximum ...uint16) *Receiver {
	rm := DefaultReceiveMaximum
	if len(receiveMaximum) > 0 && receiveMaximum[0] != 0 {
		rm = receiveMaximum[0]
	}
	return &Receiver{
		pending:        make(map[uint16]*inboundMessage),
		receiveMaximum: rm,
		connected:      true,
	}
}

// HandlePublish processes an inbound PUBLISH. The returned messages are the
// application deliveries for this call. A QoS 2 PUBLISH is delivered exactly
// once; repeat PUBLISH packets for a latched identifier only provoke another
// PUBREC.
func (r *Receiver) HandlePublish(p Packet) ([]Packet, []Message, error) {
	if !p.QoS.valid() {
		return nil, nil, ErrInvalidQoS
	}
	if p.QoS != QoS0 && p.PacketID == 0 {
		return nil, nil, ErrInvalidPacketID
	}

	msg := p.Message()
	if p.QoS == QoS0 {
		return nil, []Message{msg}, nil
	}

	r.mu.Lock()
	defer r.mu.Unlock()

	if p.QoS == QoS1 {
		// QoS 1 is at-least-once; a duplicate PUBLISH may legally be delivered
		// again. The PUBACK is generated synchronously, so no inbound window
		// slot remains occupied.
		return []Packet{NewAckPacket(PUBACK, p.PacketID, ReasonSuccess)}, []Message{msg}, nil
	}

	if _, latched := r.pending[p.PacketID]; latched {
		// Already delivered in this QoS 2 transaction and PUBREL has not been
		// received. Re-acknowledge but never deliver twice.
		return []Packet{NewAckPacket(PUBREC, p.PacketID, ReasonSuccess)}, nil, nil
	}

	if len(r.pending) >= int(r.receiveMaximum) {
		return []Packet{NewAckPacket(DISCONNECT, 0, ReasonReceiveMaximumExceeded)}, nil, ErrReceiveMaximumExceeded
	}

	r.sequence++
	r.pending[p.PacketID] = &inboundMessage{id: p.PacketID, msg: msg, seq: r.sequence}
	r.order = append(r.order, p.PacketID)
	return []Packet{NewAckPacket(PUBREC, p.PacketID, ReasonSuccess)}, []Message{msg}, nil
}

// HandlePUBREL completes a QoS 2 transaction. If the identifier is latched the
// message was already delivered and PUBCOMP(Success) is emitted. PUBREL for an
// unknown identifier is answered with PUBCOMP(0x92) but does not deliver
// anything.
func (r *Receiver) HandlePUBREL(p Packet) ([]Packet, error) {
	if p.PacketID == 0 {
		return nil, ErrInvalidPacketID
	}
	r.mu.Lock()
	defer r.mu.Unlock()

	if _, ok := r.pending[p.PacketID]; !ok {
		return []Packet{NewAckPacket(PUBCOMP, p.PacketID, ReasonPacketIdentifierNotFound)}, nil
	}
	r.releaseLocked(p.PacketID)
	return []Packet{NewAckPacket(PUBCOMP, p.PacketID, ReasonSuccess)}, nil
}

// Connect marks the transport connected. With cleanStart=true all latched
// inbound QoS 2 state is discarded, as required for a new session.
func (r *Receiver) Connect(cleanStart bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if cleanStart {
		r.resetLocked()
	}
	r.connected = true
}

// Disconnect marks the transport disconnected. Latched Packet Identifiers are
// retained for a CleanStart=false resume.
func (r *Receiver) Disconnect() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.connected = false
}

// SetReceiveMaximum updates the local inbound Receive Maximum. It does not
// evict already-latched transactions; they must finish with PUBREL.
func (r *Receiver) SetReceiveMaximum(receiveMaximum uint16) error {
	if receiveMaximum == 0 {
		return ErrInvalidReceiveMaximum
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	r.receiveMaximum = receiveMaximum
	return nil
}

// PendingCount returns the number of latched QoS 2 identifiers.
func (r *Receiver) PendingCount() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.pending)
}

// ReceiveMaximum returns the local inbound Receive Maximum.
func (r *Receiver) ReceiveMaximum() uint16 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.receiveMaximum
}

// Connected reports the transport state.
func (r *Receiver) Connected() bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.connected
}

// PendingPacketIDs returns latched identifiers in first-delivery order.
func (r *Receiver) PendingPacketIDs() []uint16 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return append([]uint16(nil), r.order...)
}

// Pending returns latched messages in first-delivery order.
func (r *Receiver) Pending() []InboundRecord {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]InboundRecord, 0, len(r.order))
	for _, id := range r.order {
		item := r.pending[id]
		if item == nil {
			continue
		}
		out = append(out, InboundRecord{
			PacketID: item.id,
			Message:  cloneMessage(item.msg),
			Sequence: item.seq,
		})
	}
	return out
}

// Snapshot returns a stable copy of the receiver state.
func (r *Receiver) Snapshot() ReceiverState {
	r.mu.Lock()
	defer r.mu.Unlock()
	state := ReceiverState{
		ReceiveMaximum: r.receiveMaximum,
		Pending:        make([]InboundRecord, 0, len(r.order)),
		Sequence:       r.sequence,
		Connected:      r.connected,
	}
	for _, id := range r.order {
		item := r.pending[id]
		if item == nil {
			continue
		}
		state.Pending = append(state.Pending, InboundRecord{
			PacketID: item.id,
			Message:  cloneMessage(item.msg),
			Sequence: item.seq,
		})
	}
	return state
}

// Restore replaces the receiver with persisted state after validating it.
func (r *Receiver) Restore(state ReceiverState) error {
	rm := state.ReceiveMaximum
	if rm == 0 {
		rm = DefaultReceiveMaximum
	}
	pending := make(map[uint16]*inboundMessage, len(state.Pending))
	order := make([]uint16, 0, len(state.Pending))
	sequence := state.Sequence
	for i, record := range state.Pending {
		if record.PacketID == 0 {
			return fmt.Errorf("%w: zero packet identifier", ErrInvalidSnapshot)
		}
		if _, duplicate := pending[record.PacketID]; duplicate {
			return fmt.Errorf("%w: duplicate packet identifier %d", ErrInvalidSnapshot, record.PacketID)
		}
		if record.Message.QoS != QoS2 {
			return fmt.Errorf("%w: latched message is not QoS 2", ErrInvalidSnapshot)
		}
		seq := record.Sequence
		if seq == 0 {
			seq = uint64(i + 1)
		}
		if seq > sequence {
			sequence = seq
		}
		pending[record.PacketID] = &inboundMessage{
			id:  record.PacketID,
			msg: cloneMessage(record.Message),
			seq: seq,
		}
		order = append(order, record.PacketID)
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	r.pending = pending
	r.order = order
	r.receiveMaximum = rm
	r.sequence = sequence
	// A network connection is not part of persistent session state.
	r.connected = false
	return nil
}

// Reset clears all latched inbound state and leaves the transport connected.
func (r *Receiver) Reset() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.resetLocked()
	r.connected = true
}

func (r *Receiver) resetLocked() {
	r.pending = make(map[uint16]*inboundMessage)
	r.order = nil
	r.sequence = 0
}

func (r *Receiver) releaseLocked(packetID uint16) {
	delete(r.pending, packetID)
	for i, id := range r.order {
		if id == packetID {
			r.order = append(r.order[:i], r.order[i+1:]...)
			break
		}
	}
}
