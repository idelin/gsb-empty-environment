package lacp

import (
	"errors"
	"sync"
	"time"
)

// IEEE 802.1AX timing constants.
const (
	ShortTimeoutTime   = 3 * time.Second
	LongTimeoutTime    = 90 * time.Second
	AggregateWaitTime  = 2 * time.Second
	FastPeriodicTime   = 1 * time.Second
	SlowPeriodicTime   = 30 * time.Second
	ExpiredTimeoutTime = 3 * time.Second
)

// maxTXPerSecond is the per-port LACPDU rate limit: no more than three
// transmissions in any rolling one-second window.
const maxTXPerSecond = 3

// RXState is the per-port Receive machine state.
type RXState int

const (
	RXInitialize RXState = iota
	RXPortDisabled
	RXExpired
	RXLACPDisabled
	RXDefaulted
	RXCurrent
)

// String implements fmt.Stringer.
func (s RXState) String() string {
	switch s {
	case RXInitialize:
		return "INITIALIZE"
	case RXPortDisabled:
		return "PORT_DISABLED"
	case RXExpired:
		return "EXPIRED"
	case RXLACPDisabled:
		return "LACP_DISABLED"
	case RXDefaulted:
		return "DEFAULTED"
	case RXCurrent:
		return "CURRENT"
	default:
		return "UNKNOWN"
	}
}

// PeriodicState is the Periodic Transmission machine state.
type PeriodicState int

const (
	PeriodicNone PeriodicState = iota
	PeriodicSlow
	PeriodicFast
	PeriodicTX
)

// String implements fmt.Stringer.
func (s PeriodicState) String() string {
	switch s {
	case PeriodicNone:
		return "NONE"
	case PeriodicSlow:
		return "SLOW"
	case PeriodicFast:
		return "FAST"
	case PeriodicTX:
		return "PERIODIC_TX"
	default:
		return "UNKNOWN"
	}
}

// MUXState is the coupled control Multiplexer machine state.
type MUXState int

const (
	MUXDetached MUXState = iota
	MUXWaiting
	MUXAttached
	MUXCollectingDistributing
)

// String implements fmt.Stringer.
func (s MUXState) String() string {
	switch s {
	case MUXDetached:
		return "DETACHED"
	case MUXWaiting:
		return "WAITING"
	case MUXAttached:
		return "ATTACHED"
	case MUXCollectingDistributing:
		return "COLLECTING_DISTRIBUTING"
	default:
		return "UNKNOWN"
	}
}

// Selection is the Selection Logic decision for a port.
type Selection int

const (
	SelectionUnselected Selection = iota
	SelectionSelected
	SelectionStandby
)

// String implements fmt.Stringer.
func (s Selection) String() string {
	switch s {
	case SelectionUnselected:
		return "UNSELECTED"
	case SelectionSelected:
		return "SELECTED"
	case SelectionStandby:
		return "STANDBY"
	default:
		return "UNKNOWN"
	}
}

// GroupConfig configures an LACP aggregator (one admin key / one MUX group).
type GroupConfig struct {
	SystemPriority    uint16
	System            [6]byte
	AdminKey          uint16
	MaxActiveLinks    int
	ShortTimeout      bool
	Active            bool
	CollectorMaxDelay uint16
	// OnTransmit, when set, receives every LACPDU actually transmitted.
	OnTransmit func(portID uint16, pdu []byte)
	// OnSelectionChange, when set, reports Selection Logic decisions.
	OnSelectionChange func(portID uint16, selection Selection)
	// OnMUXChange, when set, reports MUX machine transitions.
	OnMUXChange func(portID uint16, state MUXState)
}

// PortConfig configures a member port.
type PortConfig struct {
	Number   uint16
	Priority uint16
}

// Group is a single LACP aggregator with its member ports and shared Actor
// identity. All methods are safe for concurrent use.
type Group struct {
	mu        sync.Mutex
	cfg       GroupConfig
	ports     []*Port
	portByID  map[uint16]*Port
	now       time.Duration
	wallStart time.Time
}

// Port is one LACP member port with its four cooperating state machines.
type Port struct {
	group *Group
	cfg   PortConfig

	enabled      bool
	lacpDisabled bool

	rx           RXState
	currentWhile time.Duration

	periodic      PeriodicState
	periodicTimer time.Duration

	selection    Selection
	mux          MUXState
	waitWhile    time.Duration
	actorSync    bool
	collecting   bool
	distributing bool

	partnerValid bool
	partner      InfoTLV
	partnerView  InfoTLV

	ntt      bool
	txWindow []time.Duration

	stats PortStats
}

// PortStats holds per-port counters.
type PortStats struct {
	PDUsReceived    uint64
	PDUsMalformed   uint64
	PDUsTransmitted uint64
	TXRateLimited   uint64
}

// PortStatus is a point-in-time snapshot of a port.
type PortStatus struct {
	PortNumber   uint16
	PortPriority uint16
	RX           RXState
	Periodic     PeriodicState
	Selection    Selection
	MUX          MUXState
	Sync         bool
	Collecting   bool
	Distributing bool
	NTT          bool
	PartnerValid bool
	Partner      InfoTLV
	Stats        PortStats
}

var (
	errInvalidMaxActive  = errors.New("lacp: MaxActiveLinks must not be negative")
	errInvalidPortNumber = errors.New("lacp: port number must be non-zero")
	errDuplicatePort     = errors.New("lacp: duplicate port number")
	errUnknownPort       = errors.New("lacp: unknown port")
)

// NewGroup constructs an aggregator. MaxActiveLinks defaults to the number of
// member ports when not positive.
func NewGroup(cfg GroupConfig) (*Group, error) {
	if cfg.MaxActiveLinks < 0 {
		return nil, errInvalidMaxActive
	}
	return &Group{
		cfg:      cfg,
		portByID: make(map[uint16]*Port),
	}, nil
}

// AddPort registers a member port in the aggregator.
func (g *Group) AddPort(cfg PortConfig) (*Port, error) {
	g.mu.Lock()
	defer g.mu.Unlock()
	if cfg.Number == 0 {
		return nil, errInvalidPortNumber
	}
	if _, exists := g.portByID[cfg.Number]; exists {
		return nil, errDuplicatePort
	}
	p := &Port{
		group:    g,
		cfg:      cfg,
		enabled:  true,
		rx:       RXInitialize,
		periodic: PeriodicNone,
		mux:      MUXDetached,
	}
	p.enterRX(RXInitialize)
	g.ports = append(g.ports, p)
	g.portByID[cfg.Number] = p
	g.stepLocked()
	return p, nil
}

// SetEnabled administers link up/down. A disabled link immediately leaves the
// aggregator, triggering standby promotion.
func (g *Group) SetEnabled(portID uint16, enabled bool) error {
	g.mu.Lock()
	defer g.mu.Unlock()
	p, ok := g.portByID[portID]
	if !ok {
		return errUnknownPort
	}
	if p.enabled == enabled {
		return nil
	}
	p.enabled = enabled
	p.ntt = true
	g.stepLocked()
	return nil
}

// SetLACPDisabled administers LACP enable/disable (operational key toggle).
func (g *Group) SetLACPDisabled(portID uint16, disabled bool) error {
	g.mu.Lock()
	defer g.mu.Unlock()
	p, ok := g.portByID[portID]
	if !ok {
		return errUnknownPort
	}
	if p.lacpDisabled == disabled {
		return nil
	}
	p.lacpDisabled = disabled
	p.ntt = true
	g.stepLocked()
	return nil
}

// NotifyNTT asserts Need-To-Transmit on a port so that a LACPDU is sent on the
// next evaluation, subject to the per-port 3 pps rate limit.
func (g *Group) NotifyNTT(portID uint16) error {
	g.mu.Lock()
	defer g.mu.Unlock()
	p, ok := g.portByID[portID]
	if !ok {
		return errUnknownPort
	}
	p.ntt = true
	g.stepLocked()
	return nil
}

// HandlePDU feeds a received 110-octet LACPDU to the port RX machine.
func (g *Group) HandlePDU(portID uint16, frame []byte) error {
	g.mu.Lock()
	defer g.mu.Unlock()
	p, ok := g.portByID[portID]
	if !ok {
		return errUnknownPort
	}
	pdu, err := ParseLACPDU(frame)
	if err != nil {
		p.stats.PDUsMalformed++
		return err
	}
	p.receivePDU(pdu)
	g.stepLocked()
	return nil
}

// Tick advances every state machine using the wall clock. It is intended to be
// called periodically by the control plane.
func (g *Group) Tick() {
	g.mu.Lock()
	defer g.mu.Unlock()
	if g.wallStart.IsZero() {
		g.wallStart = time.Now()
	}
	g.now = time.Since(g.wallStart)
	g.stepLocked()
}

// TickVirtual advances the machines with an explicit monotonic offset, making
// timing behaviour fully deterministic for testing.
func (g *Group) TickVirtual(elapsed time.Duration) {
	g.mu.Lock()
	defer g.mu.Unlock()
	g.now += elapsed
	g.stepLocked()
}

// Status returns a snapshot of every member port.
func (g *Group) Status() []PortStatus {
	g.mu.Lock()
	defer g.mu.Unlock()
	out := make([]PortStatus, 0, len(g.ports))
	for _, p := range g.ports {
		out = append(out, p.statusLocked())
	}
	return out
}

// PortStatus returns the snapshot for one port.
func (g *Group) GetPortStatus(portID uint16) (PortStatus, error) {
	g.mu.Lock()
	defer g.mu.Unlock()
	p, ok := g.portByID[portID]
	if !ok {
		return PortStatus{}, errUnknownPort
	}
	return p.statusLocked(), nil
}

func (p *Port) statusLocked() PortStatus {
	return PortStatus{
		PortNumber:   p.cfg.Number,
		PortPriority: p.cfg.Priority,
		RX:           p.rx,
		Periodic:     p.periodic,
		Selection:    p.selection,
		MUX:          p.mux,
		Sync:         p.actorSync,
		Collecting:   p.collecting,
		Distributing: p.distributing,
		NTT:          p.ntt,
		PartnerValid: p.partnerValid,
		Partner:      p.partner,
		Stats:        p.stats,
	}
}

// stepLocked runs one evaluation of every machine. Calling it after a received
// PDU or administrative event produces an immediate response rather than
// waiting for the next tick.
func (g *Group) stepLocked() {
	for _, p := range g.ports {
		p.runRX()
		p.runPeriodic()
	}
	g.runSelection()
	for _, p := range g.ports {
		p.runMUX()
	}
	for _, p := range g.ports {
		p.tryTransmit()
	}
}
