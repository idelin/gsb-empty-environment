// Package recovery implements a public-history-only durable recovery
// strategy for a fixed-frame scheduler that uses authenticated encryption.
//
// The package models an isolated execution host that may lose the last
// acknowledgment before a crash. Recovery decisions are functions of the
// common public history only (line, slot, frame length, reconnect requests,
// close results and durable lookup results). Hidden state, in particular
// whether a secret task has finished, never influences a decision.
//
// Every actual seal binds the key epoch, the public plan, the slot number and
// the transaction digest. When the send result is unknown the strategy may
// only retrieve and retransmit the already sealed frame; sealing different
// content under the same nonce is rejected by the transition semantics and by
// the independent certificate verifier.
package recovery

import "errors"

// LineID identifies a communication line.
type LineID string

// SlotID identifies a fixed scheduler slot.
type SlotID int

// Epoch is a key generation (epoch) identifier.
type Epoch int

// TxDigest is a public transaction digest.
type TxDigest string

// CloseResult is the publicly observable result of a close request.
type CloseResult int

const (
	// CloseNotRequested means no close has been observed on the line.
	CloseNotRequested CloseResult = iota
	// CloseAccepted means the line closed cleanly (all frames acknowledged).
	CloseAccepted
	// CloseRejected means the line refused to close (work remains).
	CloseRejected
)

// Delivery records what the host knows about a required frame.
type Delivery int

const (
	// DeliveryUnknown means no acknowledgment has ever been observed.
	DeliveryUnknown Delivery = iota
	// DeliveryConfirmed means an acknowledgment was observed.
	DeliveryConfirmed
)

// TriMaybe is the three-valued result of a durable lookup.
type TriMaybe int

const (
	// TriUnknown is returned when missing receipts are hidden: the lookup
	// cannot distinguish "absent" from "present".
	TriUnknown TriMaybe = iota
	// TriAbsent means the durable store definitively has no such frame.
	TriAbsent
	// TriPresent means the durable store returned the sealed frame.
	TriPresent
)

// Binding is the authenticated data attached to every actual seal.
// It binds the key epoch, the public plan, the slot and the transaction.
type Binding struct {
	Epoch Epoch    `json:"epoch"`
	Plan  string   `json:"plan"`
	Slot  SlotID   `json:"slot"`
	Tx    TxDigest `json:"tx"`
}

// Digest returns the canonical public binding digest.
func (b Binding) Digest() string {
	return joinDigest("binding",
		itoa(int(b.Epoch)), b.Plan, itoa(int(b.Slot)), string(b.Tx))
}

// SealedFrame is the durable record of an actual seal.
type SealedFrame struct {
	Binding Binding `json:"binding"`
	Nonce   string  `json:"nonce"`
	// Cipher and Length are public durable data. Secret is the hidden payload
	// that was authenticated; it never appears in a public observation.
	Cipher string `json:"cipher"`
	Length int    `json:"length"`
	Secret string `json:"secret"`
}

// FrameGoal is a frame the host must deliver.
type FrameGoal struct {
	Binding Binding `json:"binding"`
	Secret  string  `json:"secret"`
	// Delivered records that the frame reached the peer even though no ack
	// was observed (the uncertain last-send case).
	Delivered bool `json:"delivered"`
	// Status is the publicly known delivery status.
	Status Delivery `json:"status"`
	// AckPending means the next send may still lose its acknowledgment.
	// It is a one-shot transient: once an ack is lost, a later retransmit
	// is confirmed, which keeps the worst-case frame count finite.
	AckPending bool `json:"ack_pending"`
	// LostOnce records that the uncertain last send already lost its ack.
	// The next retransmit is then guaranteed to confirm.
	LostOnce bool `json:"lost_once"`
}

// LineState describes a line and its possible reconnect successors.
type LineState struct {
	Active     bool     `json:"active"`
	Successors []LineID `json:"successors,omitempty"`
}

// World is a concrete possible world (one compatible send history).
type World struct {
	// Name is a label only; it is not part of the state digest.
	Name string `json:"name"`
	// SecretTaskEnded is hidden state. It must never drive a public decision.
	SecretTaskEnded bool `json:"secret_task_ended"`

	OpenLine    LineID                  `json:"open_line"`
	CurrentSlot SlotID                  `json:"current_slot"`
	Lines       map[LineID]LineState    `json:"lines"`
	Store       map[string]*SealedFrame `json:"store"`
	Required    map[string]*FrameGoal   `json:"required"`
	Closed      map[LineID]CloseResult  `json:"closed"`
}

// ActionKind enumerates the host-level operations a strategy may choose.
type ActionKind int

const (
	ActReconnect ActionKind = iota + 1
	ActClose
	ActLookup
	// ActTransmit performs an actual seal and sends the fresh frame.
	ActTransmit
	// ActResend retrieves an already sealed frame and retransmits it.
	ActResend
)

// String renders the action kind for certificates and diagnostics.
func (k ActionKind) String() string {
	switch k {
	case ActReconnect:
		return "reconnect"
	case ActClose:
		return "close"
	case ActLookup:
		return "lookup"
	case ActTransmit:
		return "transmit"
	case ActResend:
		return "resend"
	default:
		return "unknown"
	}
}

// Action is a strategy move. The struct carries no hidden-state field, so a
// policy structurally cannot branch on secret task completion.
type Action struct {
	Kind  ActionKind `json:"kind"`
	Line  LineID     `json:"line,omitempty"`
	Slot  SlotID     `json:"slot,omitempty"`
	Epoch Epoch      `json:"epoch,omitempty"`
	Plan  string     `json:"plan,omitempty"`
	Tx    TxDigest   `json:"tx,omitempty"`
	Nonce string     `json:"nonce,omitempty"`
	// Secret is host-side input for a fresh seal. It is never serialized into
	// a certificate, so an exported strategy artifact cannot contain it.
	Secret string `json:"-"`
	Length int    `json:"length,omitempty"`
}

// ObsKind enumerates the public observation kinds.
type ObsKind int

const (
	ObsTransmit ObsKind = iota + 1
	ObsReconnect
	ObsClose
	ObsLookup
)

// String renders the observation kind.
func (k ObsKind) String() string {
	switch k {
	case ObsTransmit:
		return "transmit"
	case ObsReconnect:
		return "reconnect"
	case ObsClose:
		return "close"
	case ObsLookup:
		return "lookup"
	default:
		return "unknown"
	}
}

// Observation is a piece of common public history. All fields are comparable,
// so observations can be used as map keys and belief-partition keys.
type Observation struct {
	Kind   ObsKind     `json:"kind"`
	Line   LineID      `json:"line,omitempty"`
	Slot   SlotID      `json:"slot,omitempty"`
	Length int         `json:"length,omitempty"`
	To     LineID      `json:"to,omitempty"`
	Result CloseResult `json:"result,omitempty"`
	Found  TriMaybe    `json:"found,omitempty"`
	Nonce  string      `json:"nonce,omitempty"`
	Cipher string      `json:"cipher,omitempty"`
}

// Transition is one possible outcome of applying an action in a world.
type Transition struct {
	World *World
	Obs   Observation
}

// Sentinel errors explain why an action is not legal in a world. They double
// as machine-readable infeasibility witnesses.
var (
	// ErrNonceReuse means a fresh seal was attempted with a nonce that is
	// already bound to a sealed frame: sealing other content under the same
	// nonce is forbidden.
	ErrNonceReuse = errors.New("recovery: nonce already sealed; cannot seal different content under the same nonce")
	// ErrNoSealedFrame means a retransmit was requested but the durable
	// store holds no sealed frame for that nonce.
	ErrNoSealedFrame = errors.New("recovery: no sealed frame for nonce; retransmit impossible")
	// ErrLineNotOpen means the target line is not open.
	ErrLineNotOpen = errors.New("recovery: line is not open")
	// ErrLineStillOpen means reconnect was requested on a live line.
	ErrLineStillOpen = errors.New("recovery: line still open; disconnect before reconnect")
	// ErrNoSuccessor means the line has no possible reconnect successor.
	ErrNoSuccessor = errors.New("recovery: line has no reconnect successor")
	// ErrSlotMismatch means the action slot does not match the scheduler slot.
	ErrSlotMismatch = errors.New("recovery: slot mismatch with public schedule")
	// ErrBindingMismatch means the action binding does not match the goal
	// binding (epoch, plan, slot or transaction digest differs).
	ErrBindingMismatch = errors.New("recovery: seal binding does not match required epoch/plan/slot/tx")
	// ErrUnknownGoal means no required frame exists for that nonce.
	ErrUnknownGoal = errors.New("recovery: no required frame for nonce")
	// ErrUnknownLine means the referenced line does not exist.
	ErrUnknownLine = errors.New("recovery: unknown line")
	// ErrUnknownAction means the action kind is not supported.
	ErrUnknownAction = errors.New("recovery: unknown action kind")
	// ErrEmptyNonce means an action carried an empty nonce.
	ErrEmptyNonce = errors.New("recovery: empty nonce")
)
