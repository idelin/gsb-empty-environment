// Package dplpmtud implements the Datagram Packetization Layer Path MTU
// Discovery (DPLPMTUD) state machine defined in RFC 8899.
//
// DPLPMTUD lets a datagram transport (QUIC, UDP-based protocols, etc.)
// discover a safe Packetization Layer Path MTU (PLPMTU) using only in-band
// probe packets, without relying on ICMP Packet Too Big (PTB) messages.
// ICMP PTB messages are consumed as optional, forgery-checked hints only.
//
// The state machine runs the five states of RFC 8899 section 5:
//
//   - StateDisabled: discovery is switched off.
//   - StateBase: the base probe (MIN_PLPMTU) is being validated.
//   - StateSearch: larger probe sizes are being explored.
//   - StateSearchComplete: a PLPMTU is confirmed and in use.
//   - StateError: the base probe could not be validated (black hole at the
//     minimum supported size).
//
// The package only depends on the Go standard library. It does not send
// packets or spawn goroutines itself: the transport plugs in a ProbeSender,
// drives probe outcomes through ProbeAcked/ProbeLost and periodically calls
// Poll (or schedules wakeups from the exposed timer deadlines). This makes the
// state machine fully deterministic and straightforward to test.
package dplpmtud

import (
	"errors"
	"sync"
	"time"
)

// State is one of the five DPLPMTUD states from RFC 8899 section 5.
type State int

const (
	// StateDisabled corresponds to DISABLED.
	StateDisabled State = iota
	// StateBase corresponds to BASE.
	StateBase
	// StateSearch corresponds to SEARCH.
	StateSearch
	// StateSearchComplete corresponds to SEARCH_COMPLETE.
	StateSearchComplete
	// StateError corresponds to ERROR.
	StateError
)

// String returns the RFC name of the state.
func (s State) String() string {
	switch s {
	case StateDisabled:
		return "DISABLED"
	case StateBase:
		return "BASE"
	case StateSearch:
		return "SEARCH"
	case StateSearchComplete:
		return "SEARCH_COMPLETE"
	case StateError:
		return "ERROR"
	default:
		return "UNKNOWN"
	}
}

// SearchMode selects how PROBED_SIZE candidates are explored in SEARCH.
type SearchMode int

const (
	// SearchBinary performs the binary search of RFC 8899 section 5.3.2:
	// the next probe size is the midpoint of the current search range.
	SearchBinary SearchMode = iota
	// SearchStep performs the additive search of RFC 8899 section 5.3.1:
	// each probe grows PROBED_SIZE by Config.SearchStep until the maximum
	// is reached or a probe fails.
	SearchStep
)

// Sentinel errors returned for bad configuration or calls that are illegal
// in the current state.
var (
	ErrDisabled       = errors.New("dplpmtud: discovery is disabled")
	ErrAlreadyEnabled = errors.New("dplpmtud: discovery already enabled")
	ErrInvalidConfig  = errors.New("dplpmtud: invalid configuration")
	ErrInvalidPTB     = errors.New("dplpmtud: PTB message rejected by range validation")
)

// Clock abstracts time so the state machine can be driven deterministically in
// tests. The zero time.Time means "no deadline".
type Clock interface {
	Now() time.Time
}

// wallClock is the default Clock backed by the standard time package.
type wallClock struct{}

func (wallClock) Now() time.Time { return time.Now() }

// ProbeSender emits a packetization layer probe packet of the requested size
// (in bytes of packetization layer payload). Implementations build and
// transmit the probe and, once the peer confirms it or loss is detected,
// report the outcome back through ProbeAcked/ProbeLost.
type ProbeSender interface {
	SendProbe(size int)
}

// StateChangeFunc is an optional hook invoked after every state transition.
// It must not call back into the Machine (that would deadlock); it is intended
// for logging and metrics.
type StateChangeFunc func(from, to State)

// Config holds the RFC 8899 section 8 parameters and the protocol-specific
// packetization layer properties. All sizes are expressed in bytes.
type Config struct {
	// MinPMTU is MIN_PLPMTU, the smallest PLPMTU the transport supports.
	// For an IPv6/IPv4 datagram transport 1200/1280 are the typical floors.
	MinPMTU int

	// BasePMTU is BASE_PLPMTU, the size probed first and re-validated after
	// suspected black holes. Defaults to MinPMTU.
	BasePMTU int

	// MaxPMTU is MAX_PLPMTU, the upper bound of the search range.
	MaxPMTU int

	// HeaderOverhead is the packetization layer header overhead (H)
	// subtracted from a PLPMTU to derive the MPS: MPS = PLPMTU - H.
	HeaderOverhead int

	// MinMPS is the guaranteed minimum Maximum Packet Size. CurrentMPS never
	// returns a value below MinMPS.
	MinMPS int

	// MaxProbes is MAX_PROBES: the number of consecutive failed probe
	// packets tolerated before a probe size is declared lost (RFC 8899
	// section 5.1.3).
	MaxProbes int

	// ProbeTimeout is the probe timer (RFC 8899 section 8.2). A probe that
	// remains unacknowledged for this long counts as one failed attempt.
	ProbeTimeout time.Duration

	// RaiseTimer is PMTU_RAISE_TIMER: after a successful search, wait this
	// long before trying to raise the PLPMTU again (RFC 8899 section 8.3).
	RaiseTimer time.Duration

	// ErrorRetryTimer bounds how long the machine stays in ERROR before
	// re-validating the base probe, ensuring an ERROR condition can never
	// become a permanent black hole.
	ErrorRetryTimer time.Duration

	// Mode selects binary or additive (step) exploration.
	Mode SearchMode

	// SearchStep is the additive increment used in SearchStep mode. It is
	// ignored by SearchBinary.
	SearchStep int
}

func (c *Config) defaults() {
	if c.MinPMTU == 0 {
		c.MinPMTU = 1200
	}
	if c.BasePMTU == 0 {
		c.BasePMTU = c.MinPMTU
	}
	if c.MaxPMTU == 0 {
		c.MaxPMTU = 1500
	}
	if c.MaxProbes == 0 {
		c.MaxProbes = 3
	}
	if c.ProbeTimeout == 0 {
		c.ProbeTimeout = 15 * time.Second
	}
	if c.RaiseTimer == 0 {
		c.RaiseTimer = 10 * time.Minute
	}
	if c.ErrorRetryTimer == 0 {
		c.ErrorRetryTimer = 30 * time.Second
	}
	if c.Mode == SearchStep && c.SearchStep <= 0 {
		c.SearchStep = 128
	}
	if c.MinMPS == 0 {
		c.MinMPS = c.MinPMTU - c.HeaderOverhead
	}
}

func (c Config) validate() error {
	if c.MinPMTU <= 0 || c.BasePMTU <= 0 || c.MaxPMTU <= 0 {
		return ErrInvalidConfig
	}
	if c.MinPMTU > c.BasePMTU || c.BasePMTU > c.MaxPMTU {
		return ErrInvalidConfig
	}
	if c.HeaderOverhead < 0 || c.HeaderOverhead >= c.MinPMTU {
		return ErrInvalidConfig
	}
	if c.MinMPS <= 0 || c.MinMPS > c.MinPMTU-c.HeaderOverhead {
		return ErrInvalidConfig
	}
	if c.MaxProbes <= 0 || c.ProbeTimeout <= 0 || c.RaiseTimer <= 0 || c.ErrorRetryTimer <= 0 {
		return ErrInvalidConfig
	}
	if c.Mode != SearchBinary && c.Mode != SearchStep {
		return ErrInvalidConfig
	}
	return nil
}

// Option customizes a Machine at construction.
type Option func(*Machine)

// WithClock injects a Clock, primarily for testing with a controllable clock.
func WithClock(c Clock) Option {
	return func(m *Machine) { m.clock = c }
}

// WithStateChangeHook registers a hook fired on every state transition.
func WithStateChangeHook(f StateChangeFunc) Option {
	return func(m *Machine) { m.onChange = f }
}

// Machine is the DPLPMTUD state machine. A Machine is safe for concurrent use.
type Machine struct {
	mu     sync.Mutex
	cfg    Config
	sender ProbeSender
	clock  Clock

	state State

	// basePMTU is BASE_PLPMTU (may be lowered by a validated PTB at the base).
	basePMTU int
	// maxPMTU is the current MAX_PLPMTU (may be lowered by a validated PTB).
	maxPMTU int
	// probeSize is PROBED_SIZE, the size of the probe currently in flight.
	probeSize int
	// probeCount is the consecutive-failure counter for probeSize.
	probeCount int

	// Search range bookkeeping.
	searchLow  int // largest size known to work (inclusive lower bound)
	searchHigh int // smallest failed size, or maxPMTU while unexplored (inclusive)

	// blackHole is true while a search is validating a reduced range after a
	// data loss / PTB event (RFC 8899 section 5.1.4, Black Hole Probe).
	blackHole bool

	// confirmedPMTU is the PLPMTU most recently validated by an acknowledged
	// probe. It is the value used to size non-probe data packets.
	confirmedPMTU int

	// Timer deadlines; the zero value means the timer is not armed.
	probeDeadline time.Time
	raiseDeadline time.Time
	errorDeadline time.Time

	// Observability counters.
	probesSent     int
	probesAcked    int
	probesFailed   int
	ptbAccepted    int
	ptbRejected    int
	dataLossEvents int

	onChange StateChangeFunc
}

// NewMachine creates a DPLPMTUD machine in DISABLED. Call Enable to start
// discovery.
func NewMachine(sender ProbeSender, cfg Config, opts ...Option) (*Machine, error) {
	if sender == nil {
		return nil, ErrInvalidConfig
	}
	cfg.defaults()
	if err := cfg.validate(); err != nil {
		return nil, err
	}
	m := &Machine{
		cfg:      cfg,
		sender:   sender,
		clock:    wallClock{},
		state:    StateDisabled,
		basePMTU: cfg.BasePMTU,
		maxPMTU:  cfg.MaxPMTU,
	}
	for _, opt := range opts {
		opt(m)
	}
	if m.clock == nil {
		m.clock = wallClock{}
	}
	return m, nil
}

// State returns the current RFC 8899 state.
func (m *Machine) State() State {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.state
}

// Metrics is a point-in-time snapshot useful for logging and tests.
type Metrics struct {
	ProbesSent     int
	ProbesAcked    int
	ProbesFailed   int
	PTBAccepted    int
	PTBRejected    int
	DataLossEvents int
}

// Snapshot returns the current observability counters.
func (m *Machine) Snapshot() Metrics {
	m.mu.Lock()
	defer m.mu.Unlock()
	return Metrics{
		ProbesSent:     m.probesSent,
		ProbesAcked:    m.probesAcked,
		ProbesFailed:   m.probesFailed,
		PTBAccepted:    m.ptbAccepted,
		PTBRejected:    m.ptbRejected,
		DataLossEvents: m.dataLossEvents,
	}
}

// ProbedSize returns the size of the probe currently in flight.
func (m *Machine) ProbedSize() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.probeSize
}

// ConfirmedPLPMTU returns the most recently validated PLPMTU.
func (m *Machine) ConfirmedPLPMTU() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.confirmedPMTU
}

// BasePLPMTU returns the current BASE_PLPMTU.
func (m *Machine) BasePLPMTU() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.basePMTU
}

// MaxPLPMTU returns the current MAX_PLPMTU.
func (m *Machine) MaxPLPMTU() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.maxPMTU
}
