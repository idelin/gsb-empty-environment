package ikechild

import (
	"crypto/rand"
	"encoding/binary"
	"errors"
	"fmt"
	"sync/atomic"
)

// SPI is an IPsec Security Parameter Index. Each endpoint chooses the SPI of
// its own inbound SA; the coordinator keeps both directions in a bidirectional
// map.
type SPI uint32

// String renders the SPI in stable hex form.
func (s SPI) String() string { return fmt.Sprintf("0x%08x", uint32(s)) }

// SAState is the lifecycle state of one Child SA candidate / installed pair.
type SAState uint8

const (
	// StateCandidate: a CREATE_CHILD_SA exchange is in flight and the SA must
	// not carry traffic yet (the initiator is still awaiting its response, or
	// the pair has not been arbitrated as the winner).
	StateCandidate SAState = iota
	// StateActive: the SA is the installed, traffic-carrying Child SA.
	StateActive
	// StateDeletePending: teardown is required (arbitration loser, rekey
	// replacement or explicit close). Outbound traffic is closed; the inbound
	// ESN window may still drain late packets until DELETE/ACK convergence.
	StateDeletePending
	// StateDeleted: terminal state; SPI map entries have been removed.
	StateDeleted
)

// String returns the stable state name.
func (s SAState) String() string {
	switch s {
	case StateCandidate:
		return "candidate"
	case StateActive:
		return "active"
	case StateDeletePending:
		return "delete-pending"
	case StateDeleted:
		return "deleted"
	default:
		return "unknown"
	}
}

// Role describes which side of a CREATE_CHILD_SA exchange created an SA.
type Role uint8

const (
	// RoleUnspecified is used for SAs installed out of band (bootstrap).
	RoleUnspecified Role = 0
	// RoleInitiator means this coordinator sent the CREATE_CHILD_SA request.
	RoleInitiator Role = 1
	// RoleResponder means this coordinator answered the request.
	RoleResponder Role = 2
)

// MessageKind classifies the abstract IKEv2 messages exchanged by the state
// machine. The package does not encode IKE wire bytes; the daemon transport
// maps these to RFC 7296 payloads.
type MessageKind uint8

const (
	// MessageCreateRequest is a CREATE_CHILD_SA request (optionally carrying
	// the REKEY_SA notify).
	MessageCreateRequest MessageKind = iota + 1
	// MessageCreateResponse is a CREATE_CHILD_SA response.
	MessageCreateResponse
	// MessageDelete is an INFORMATIONAL exchange carrying a Delete payload.
	MessageDelete
	// MessageInformationalAck is the empty INFORMATIONAL response that closes
	// a DELETE exchange.
	MessageInformationalAck
)

// String returns the message kind name.
func (k MessageKind) String() string {
	switch k {
	case MessageCreateRequest:
		return "CREATE_CHILD_SA_REQUEST"
	case MessageCreateResponse:
		return "CREATE_CHILD_SA_RESPONSE"
	case MessageDelete:
		return "DELETE"
	case MessageInformationalAck:
		return "INFORMATIONAL_ACK"
	default:
		return "UNKNOWN"
	}
}

// Message is the deterministic, transport-independent representation of the
// IKEv2 messages the coordinator understands. All byte slices are owned by
// the message and must not be mutated after passing them in.
type Message struct {
	Kind       MessageKind
	ExchangeID uint64

	// Ni is the initiator nonce of a CREATE_CHILD_SA exchange (the
	// arbitration key). Nr is the responder nonce in a response.
	Ni []byte
	Nr []byte

	// InitiatorSPI is the SPI chosen by the exchange initiator for its inbound
	// SA (SA payload in the request). ResponderSPI is chosen by the responder
	// (SA payload in the response).
	InitiatorSPI SPI
	ResponderSPI SPI

	// TSi/TSr are the initiator-oriented traffic selectors (TSi = initiator
	// side, TSr = responder side), already narrowed on responses.
	TSi []TrafficSelector
	TSr []TrafficSelector

	// RekeySPI is the REKEY_SA notify SPI identifying the old Child SA pair
	// being rekeyed; either endpoint's SPI resolves to the same pair.
	RekeySPI SPI

	// DeleteSPIs lists the SPIs in a Delete payload.
	DeleteSPIs []SPI

	// AckExchangeID correlates an INFORMATIONAL_ACK with the DELETE exchange.
	AckExchangeID uint64
}

// Config configures a Coordinator.
type Config struct {
	// WindowSize is the ESN anti-replay window width for new inbound SAs.
	WindowSize int

	// AllocateSPI allocates a fresh local inbound SPI for CREATE_CHILD_SA
	// responses. If nil, a monotonic counter starting at 0x00001000 is used.
	AllocateSPI func() SPI

	// GenerateNonce produces responder nonces. If nil, 32 random bytes from
	// crypto/rand are used. Tests inject a deterministic source.
	GenerateNonce func() []byte

	// EnableEventLog records a deterministic audit trail of state transitions.
	EnableEventLog bool
}

// DefaultConfig returns the production-safe default configuration.
func DefaultConfig() Config {
	return Config{
		WindowSize:     DefaultESNWindow,
		AllocateSPI:    NewSPICounter(0x00001000).Next,
		GenerateNonce:  RandomNonce,
		EnableEventLog: false,
	}
}

// RandomNonce returns 32 cryptographically random bytes. It is the default
// nonce source for responder nonces; arbitration nonces are supplied by the
// caller (the daemon's IKE layer).
func RandomNonce() []byte {
	nonce := make([]byte, 32)
	if _, err := rand.Read(nonce); err != nil {
		// crypto/rand failure is not recoverable in practice; fall back to a
		// deterministic-but-unique value rather than returning an empty nonce.
		var buf [32]byte
		binary.BigEndian.PutUint64(buf[0:8], uint64(atomic.AddUint64(&randomFallbackCounter, 1)))
		return buf[:]
	}
	return nonce
}

var randomFallbackCounter uint64

// SPICounter is a concurrency-safe monotonic SPI allocator.
type SPICounter struct {
	next atomic.Uint32
}

// NewSPICounter returns an allocator seeded at start; the first call to Next
// returns start+1 (so seed 0x00001000 yields 0x00001001 first).
func NewSPICounter(start SPI) *SPICounter {
	c := &SPICounter{}
	c.next.Store(uint32(start))
	return c
}

// Next returns the next SPI.
func (c *SPICounter) Next() SPI {
	return SPI(c.next.Add(1))
}

// EventType enumerates coordinator audit events.
type EventType uint8

const (
	EventInstalled EventType = iota + 1
	EventRekeyStarted
	EventCreateRequest
	EventCreateResponse
	EventCollision
	EventArbitration
	EventSAActivated
	EventDeleteSent
	EventDeleteReceived
	EventDeleteUnknown
	EventAckReceived
	EventTombstoneHit
	EventResponseAfterDelete
)

// String names the event type.
func (e EventType) String() string {
	switch e {
	case EventInstalled:
		return "installed"
	case EventRekeyStarted:
		return "rekey-started"
	case EventCreateRequest:
		return "create-request"
	case EventCreateResponse:
		return "create-response"
	case EventCollision:
		return "collision"
	case EventArbitration:
		return "arbitration"
	case EventSAActivated:
		return "sa-activated"
	case EventDeleteSent:
		return "delete-sent"
	case EventDeleteReceived:
		return "delete-received"
	case EventDeleteUnknown:
		return "delete-unknown-spi"
	case EventAckReceived:
		return "ack-received"
	case EventTombstoneHit:
		return "tombstone-hit"
	case EventResponseAfterDelete:
		return "response-after-delete"
	default:
		return "unknown-event"
	}
}

// Event is one audited state-machine transition.
type Event struct {
	Type       EventType
	Message    string
	SAID       uint64
	ExchangeID uint64
	SPI        SPI
	Winner     Side
}

// SAView is a concurrency-safe value snapshot of a Child SA for callers and
// tests. Selector slices and nonces are copied.
type SAView struct {
	ID             uint64
	State          SAState
	Role           Role
	LocalSPI       SPI
	RemoteSPI      SPI
	ExchangeID     uint64
	Nonce          []byte
	Winner         bool
	OutboundClosed bool
	LocalTS        []TrafficSelector
	RemoteTS       []TrafficSelector
	Window         WindowStats
}

// Direction says which map an SPI was found in.
type Direction uint8

const (
	// DirectionInbound means the SPI is this coordinator's local inbound SPI.
	DirectionInbound Direction = iota + 1
	// DirectionOutbound means the SPI is the peer's inbound SPI (our outbound).
	DirectionOutbound
)

// String returns "inbound" or "outbound".
func (d Direction) String() string {
	switch d {
	case DirectionInbound:
		return "inbound"
	case DirectionOutbound:
		return "outbound"
	default:
		return "unknown"
	}
}

// Sentinel errors returned by coordinator operations.
var (
	// ErrUnknownSPI means no live or known SA maps to the given SPI.
	ErrUnknownSPI = errors.New("ikechild: unknown SPI")
	// ErrDuplicateSPI means an SPI is already bound to another SA.
	ErrDuplicateSPI = errors.New("ikechild: duplicate SPI")
	// ErrSANotFound means the SA id does not exist.
	ErrSANotFound = errors.New("ikechild: SA not found")
	// ErrOutboundClosed means the SA has entered half-close/teardown and no
	// further outbound packets may be sequenced.
	ErrOutboundClosed = errors.New("ikechild: outbound direction closed")
	// ErrInvalidMessage means a message failed basic validation.
	ErrInvalidMessage = errors.New("ikechild: invalid IKEv2 coordination message")
)

// ChildSA is the internal mutable SA record. All fields except the ESN window
// and outbound counter are guarded by Coordinator.mu.
type ChildSA struct {
	id             uint64
	state          SAState
	role           Role
	localSPI       SPI
	remoteSPI      SPI
	exchangeID     uint64
	nonce          []byte
	winner         bool
	outboundClosed bool
	deleteEmitted  bool
	localTS        []TrafficSelector
	remoteTS       []TrafficSelector
	inbound        *ESNWindow
	outSeq         *SeqCounter
}

func (sa *ChildSA) viewLocked() SAView {
	var window WindowStats
	if sa.inbound != nil {
		window = sa.inbound.Stats()
	}
	return SAView{
		ID:             sa.id,
		State:          sa.state,
		Role:           sa.role,
		LocalSPI:       sa.localSPI,
		RemoteSPI:      sa.remoteSPI,
		ExchangeID:     sa.exchangeID,
		Nonce:          cloneBytes(sa.nonce),
		Winner:         sa.winner,
		OutboundClosed: sa.outboundClosed,
		LocalTS:        cloneTSList(sa.localTS),
		RemoteTS:       cloneTSList(sa.remoteTS),
		Window:         window,
	}
}

func cloneBytes(in []byte) []byte {
	if in == nil {
		return nil
	}
	out := make([]byte, len(in))
	copy(out, in)
	return out
}

// RekeyRequest is the local daemon's request to start a simultaneous-capable
// Child SA rekey.
type RekeyRequest struct {
	// OldSPI identifies the existing Child SA pair via either endpoint SPI.
	OldSPI SPI
	// Nonce is this endpoint's REKEY_SA initiator nonce (arbitration key).
	// If empty, Config.GenerateNonce is used.
	Nonce []byte
	// NewLocalSPI is the SPI this endpoint chooses for its new inbound SA.
	// Zero asks the configured allocator for one.
	NewLocalSPI SPI
	// TSi/TSr are the exchange-oriented proposals: TSi is the local side
	// (this endpoint as exchange initiator), TSr the peer side.
	TSi []TrafficSelector
	TSr []TrafficSelector
}

// InboundResult is the data-plane verdict for one inbound packet.
type InboundResult struct {
	FullSeq uint64
	Verdict Verdict
	State   SAState
}
