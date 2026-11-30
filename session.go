package qos2

import (
	"encoding/json"
	"fmt"
	"io"
	"sync"
)

// StateVersion is the current persisted-state schema version.
const StateVersion = 1

// Config configures a combined session.
type Config struct {
	// ReceiveMaximum is the local inbound limit advertised to the peer. Zero
	// means DefaultReceiveMaximum (65535).
	ReceiveMaximum uint16 `json:"receive_maximum,omitempty"`
	// PeerReceiveMaximum is the initial outbound window learned from the
	// peer's CONNECT/CONNACK. Zero means DefaultReceiveMaximum (65535).
	PeerReceiveMaximum uint16 `json:"peer_receive_maximum,omitempty"`
	// StartDisconnected constructs both halves in the disconnected state. The
	// default is connected, which is convenient when constructing a session
	// for an already-established transport and for unit tests.
	StartDisconnected bool `json:"start_disconnected,omitempty"`
}

// Options is an alias for Config.
type Options = Config

// Result is the outcome of publishing or handling one event.
type Result struct {
	// PacketID is set by Session.Publish when the message was sent immediately.
	// It is zero when the message was queued or when handling an inbound
	// packet.
	PacketID uint16 `json:"packet_id,omitempty"`
	// Out contains control packets that must be written to the transport, in
	// order.
	Out []Packet `json:"out,omitempty"`
	// Delivered contains application messages delivered to the upper layer by
	// this call, in order. QoS 2 messages appear at most once per transaction.
	Delivered []Message `json:"delivered,omitempty"`
}

// Session combines the sender and receiver halves of one MQTT session.
//
// A Session is safe for concurrent use. The exported Sender and Receiver fields
// are also independently safe, but callers that manipulate both should use the
// Session methods so connection transitions and persistence are serialised.
type Session struct {
	mu sync.Mutex

	Sender   *Sender
	Receiver *Receiver
}

// NewSession creates a session. Zero or one Config may be supplied.
func NewSession(config ...Config) *Session {
	var cfg Config
	if len(config) > 0 {
		cfg = config[0]
	}
	s := &Session{
		Sender:   NewSender(cfg.PeerReceiveMaximum),
		Receiver: NewReceiver(cfg.ReceiveMaximum),
	}
	if cfg.StartDisconnected {
		s.Sender.Disconnect()
		s.Receiver.Disconnect()
	}
	return s
}

// New creates a session with default settings.
func New() *Session { return NewSession() }

// Connect models a successful CONNECT/CONNACK. peerReceiveMaximum is the
// peer's Receive Maximum; zero means the MQTT default of 65535.
//
// With cleanStart=false, in-flight PUBLISH packets are retransmitted with
// DUP=1 and in-flight release states are retransmitted as PUBREL in their
// original send order, before any queued new PUBLISH. With cleanStart=true all
// previous sender and receiver session state is discarded.
func (s *Session) Connect(cleanStart bool, peerReceiveMaximum uint16) ([]Packet, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.Receiver.Connect(cleanStart)
	return s.Sender.Connect(cleanStart, peerReceiveMaximum), nil
}

// Disconnect models a lost network connection. Persistent state is retained.
func (s *Session) Disconnect() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.Sender.Disconnect()
	s.Receiver.Disconnect()
}

// Publish submits an application message for delivery.
func (s *Session) Publish(msg Message) (Result, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	id, out, err := s.Sender.Publish(msg)
	if err != nil {
		return Result{}, err
	}
	return Result{PacketID: id, Out: out}, nil
}

// Handle processes one inbound MQTT packet and returns the packets that must
// be written in response plus any application deliveries.
func (s *Session) Handle(p Packet) (Result, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	switch p.Type {
	case PUBLISH:
		out, delivered, err := s.Receiver.HandlePublish(p)
		return Result{Out: out, Delivered: delivered}, err
	case PUBREL:
		out, err := s.Receiver.HandlePUBREL(p)
		return Result{Out: out}, err
	case PUBACK:
		out, err := s.Sender.OnPUBACK(p)
		return Result{Out: out}, err
	case PUBREC:
		out, err := s.Sender.OnPUBREC(p)
		return Result{Out: out}, err
	case PUBCOMP:
		out, err := s.Sender.OnPUBCOMP(p)
		return Result{Out: out}, err
	case DISCONNECT:
		s.Sender.Disconnect()
		s.Receiver.Disconnect()
		return Result{}, nil
	default:
		return Result{}, fmt.Errorf("%w: %s", ErrUnsupportedPacket, p.Type)
	}
}

// SetPeerReceiveMaximum updates the outbound window and returns any queued
// PUBLISH packets that become eligible.
func (s *Session) SetPeerReceiveMaximum(receiveMaximum uint16) ([]Packet, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.Sender.SetReceiveMaximum(receiveMaximum)
}

// SetLocalReceiveMaximum updates the inbound window advertised to the peer.
func (s *Session) SetLocalReceiveMaximum(receiveMaximum uint16) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.Receiver.SetReceiveMaximum(receiveMaximum)
}

// InFlightCount returns the outbound QoS 1/2 messages occupying the peer's
// Receive Maximum window.
func (s *Session) InFlightCount() int { return s.Sender.InFlightCount() }

// QueuedCount returns the number of outbound messages waiting for a slot.
func (s *Session) QueuedCount() int { return s.Sender.QueuedCount() }

// PendingCount returns the number of inbound QoS 2 messages latched until
// PUBREL.
func (s *Session) PendingCount() int { return s.Receiver.PendingCount() }

// PeerReceiveMaximum returns the outbound window.
func (s *Session) PeerReceiveMaximum() uint16 { return s.Sender.ReceiveMaximum() }

// LocalReceiveMaximum returns the inbound window.
func (s *Session) LocalReceiveMaximum() uint16 { return s.Receiver.ReceiveMaximum() }

// Connected reports whether both halves consider the transport connected.
func (s *Session) Connected() bool {
	return s.Sender.Connected() && s.Receiver.Connected()
}

// SessionState is the complete persisted form of a Session.
type SessionState struct {
	Version  int           `json:"version"`
	Sender   SenderState   `json:"sender"`
	Receiver ReceiverState `json:"receiver"`
}

// State is an alias for SessionState.
type State = SessionState

// Snapshot returns a deep, stable copy of the complete session state.
func (s *Session) Snapshot() SessionState {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.snapshotLocked()
}

func (s *Session) snapshotLocked() SessionState {
	return SessionState{
		Version:  StateVersion,
		Sender:   s.Sender.Snapshot(),
		Receiver: s.Receiver.Snapshot(),
	}
}

// Restore replaces the session state from a snapshot. The complete snapshot is
// validated by the component restorers; if the receiver half fails, the sender
// half is rolled back to its previous state.
func (s *Session) Restore(state SessionState) error {
	if state.Version != 0 && state.Version != StateVersion {
		return fmt.Errorf("%w: unsupported version %d", ErrInvalidSnapshot, state.Version)
	}
	s.mu.Lock()
	defer s.mu.Unlock()

	oldSender := s.Sender.Snapshot()
	if err := s.Sender.Restore(state.Sender); err != nil {
		return err
	}
	if err := s.Receiver.Restore(state.Receiver); err != nil {
		_ = s.Sender.Restore(oldSender)
		return err
	}
	return nil
}

// MarshalBinary serialises the session state as versioned JSON.
func (s *Session) MarshalBinary() ([]byte, error) {
	return json.Marshal(s.Snapshot())
}

// UnmarshalBinary restores session state serialised by MarshalBinary.
func (s *Session) UnmarshalBinary(data []byte) error {
	var state SessionState
	if err := json.Unmarshal(data, &state); err != nil {
		return fmt.Errorf("%w: %v", ErrInvalidSnapshot, err)
	}
	return s.Restore(state)
}

// Save writes the persisted session state to w.
func (s *Session) Save(w io.Writer) error {
	encoder := json.NewEncoder(w)
	return encoder.Encode(s.Snapshot())
}

// Load reads session state from r and restores it.
func (s *Session) Load(r io.Reader) error {
	var state SessionState
	if err := json.NewDecoder(r).Decode(&state); err != nil {
		return fmt.Errorf("%w: %v", ErrInvalidSnapshot, err)
	}
	return s.Restore(state)
}

// Clone returns an independent copy of the session. Like Restore, the clone is
// disconnected and must be connected before it can transmit.
func (s *Session) Clone() *Session {
	state := s.Snapshot()
	clone := NewSession(Config{
		ReceiveMaximum:     state.Receiver.ReceiveMaximum,
		PeerReceiveMaximum: state.Sender.ReceiveMaximum,
		StartDisconnected:  true,
	})
	if err := clone.Restore(state); err != nil {
		// A snapshot produced by this package is always restorable.
		panic(err)
	}
	return clone
}
