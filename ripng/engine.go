package ripng

import (
	"errors"
	"math/rand"
	"net/netip"
	"sort"
	"sync"
	"time"
)

// RouteState is the state-machine state of a route table entry.
type RouteState int

const (
	// StateReachable means the prefix is usable. RIP-learned reachable
	// routes are guarded by the 180 s timeout timer.
	StateReachable RouteState = iota
	// StateInvalid means the prefix is unreachable (metric 16). The entry
	// is retained and advertised as 16 until the 120 s garbage-collection
	// timer removes it physically from the table.
	StateInvalid
)

// RouteSource identifies how a route was installed.
type RouteSource int

const (
	// SourceConnected is a directly connected prefix. It never ages.
	SourceConnected RouteSource = iota
	// SourceRIP is a prefix learned from a RIPng neighbor.
	SourceRIP
)

// EventType classifies state-machine transitions reported by Tick.
type EventType int

const (
	// EventTimeout marks a reachable RIP route whose 180 s timeout fired:
	// it became unreachable (metric 16) and entered garbage collection.
	EventTimeout EventType = iota
	// EventGarbageCollected marks the physical deletion of an invalid
	// route after its 120 s garbage-collection timer fired.
	EventGarbageCollected
)

// Event describes one state-machine transition observed during Tick.
type Event struct {
	Type    EventType
	Prefix  netip.Prefix
	IfName  string
	NextHop netip.Addr
}

// Timers holds the configurable RIPng timers. Zero-valued fields are
// replaced with the RFC defaults in NewEngine.
type Timers struct {
	// Update is the regular full update interval (default 30 s).
	Update time.Duration
	// Timeout is the route invalidation timer (default 180 s).
	Timeout time.Duration
	// GarbageCollection is the delay between invalidation and physical
	// deletion (default 120 s).
	GarbageCollection time.Duration
	// TriggerMin/TriggerMax bound the random delay applied to a triggered
	// update for update coalescing (defaults 1 s and 5 s).
	TriggerMin time.Duration
	TriggerMax time.Duration
	// SuppressWindow is the minimum spacing between a regular update and a
	// triggered update; a triggered update due inside this window after a
	// full update is suppressed (default 2 s).
	SuppressWindow time.Duration
}

// DefaultTimers returns the RFC 2080 / RFC 2453 timer defaults.
func DefaultTimers() Timers {
	return Timers{
		Update:            30 * time.Second,
		Timeout:           180 * time.Second,
		GarbageCollection: 120 * time.Second,
		TriggerMin:        1 * time.Second,
		TriggerMax:        5 * time.Second,
		SuppressWindow:    2 * time.Second,
	}
}

func (t Timers) withDefaults() Timers {
	d := DefaultTimers()
	if t.Update == 0 {
		t.Update = d.Update
	}
	if t.Timeout == 0 {
		t.Timeout = d.Timeout
	}
	if t.GarbageCollection == 0 {
		t.GarbageCollection = d.GarbageCollection
	}
	if t.TriggerMin == 0 {
		t.TriggerMin = d.TriggerMin
	}
	if t.TriggerMax == 0 {
		t.TriggerMax = d.TriggerMax
	}
	if t.SuppressWindow == 0 {
		t.SuppressWindow = d.SuppressWindow
	}
	return t
}

// Route is an immutable snapshot of one routing-table entry.
type Route struct {
	Prefix  netip.Prefix
	Tag     uint16
	Metric  byte
	NextHop netip.Addr
	IfName  string
	Source  RouteSource
	State   RouteState

	// TimeoutAt is the instant a reachable RIP route becomes invalid.
	// It is zero for connected routes and for invalid routes.
	TimeoutAt time.Time
	// GCAt is the instant an invalid route is physically deleted.
	// It is zero while the route is reachable.
	GCAt time.Time
	// UpdatedAt is the last instant the entry was (re)confirmed.
	UpdatedAt time.Time
}

// InterfaceConfig configures one RIPng-enabled interface.
type InterfaceConfig struct {
	Name string
	// LinkLocal is the interface's own link-local source address. It is
	// used to reject self-originated updates and to scope advertisements.
	LinkLocal netip.Addr
	// SplitHorizon enables split horizon: routes learned via this
	// interface are never advertised back out of it.
	SplitHorizon bool
	// PoisonReverse enables poison reverse (implies split horizon):
	// routes learned via this interface are advertised back with
	// metric 16 (infinity).
	PoisonReverse bool
}

type routeEntry struct {
	Route
}

type interfaceState struct {
	cfg InterfaceConfig

	// lastFullUpdate is the instant the most recent regular full update
	// was generated; it drives triggered-update suppression.
	lastFullUpdate time.Time

	// pending/pendingAt implement triggered-update debouncing.
	pending   bool
	pendingAt time.Time

	// changed is the set of route keys whose latest change has not yet
	// been carried by an update on this interface.
	changed map[string]struct{}
}

// TriggeredUpdate is a debounced, partial response that became due.
type TriggeredUpdate struct {
	IfName   string
	Messages []*Message
}

// Engine is the RIPng routing-table state machine. It is safe for
// concurrent use.
type Engine struct {
	mu     sync.RWMutex
	clock  Clock
	rng    *rand.Rand
	timers Timers

	routes map[string]*routeEntry
	ifaces map[string]*interfaceState
}

// Errors produced by the engine.
var (
	ErrInvalidSource    = errors.New("ripng: update source must be a link-local IPv6 address")
	ErrUnknownInterface = errors.New("ripng: unknown interface")
	ErrInterfaceExists  = errors.New("ripng: interface already registered")
	ErrInvalidInterface = errors.New("ripng: invalid interface configuration")
	ErrOwnAddress       = errors.New("ripng: update sourced from a local link-local address is rejected")
	ErrPartialRequest   = errors.New("ripng: only whole-table requests (::/0, metric 16) are supported")
	ErrNotResponse      = errors.New("ripng: expected a response message")
)

// NewEngine creates a state machine driven by clock. Pass a VirtualClock
// for deterministic tests or RealClock for production. seed controls the
// triggered-update jitter randomness; timers may be zero to take defaults.
func NewEngine(clock Clock, seed int64, timers Timers) (*Engine, error) {
	if clock == nil {
		return nil, errors.New("ripng: clock is required")
	}
	t := timers.withDefaults()
	if t.TriggerMax < t.TriggerMin || t.Timeout <= 0 || t.GarbageCollection <= 0 || t.Update <= 0 {
		return nil, errors.New("ripng: invalid timer configuration")
	}
	return &Engine{
		clock:  clock,
		rng:    rand.New(rand.NewSource(seed)),
		timers: t,
		routes: make(map[string]*routeEntry),
		ifaces: make(map[string]*interfaceState),
	}, nil
}

// AddInterface registers a RIPng-enabled interface.
func (e *Engine) AddInterface(cfg InterfaceConfig) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if cfg.Name == "" || !isLinkLocalUnicast(cfg.LinkLocal) {
		return ErrInvalidInterface
	}
	if cfg.PoisonReverse && !cfg.SplitHorizon {
		return ErrInvalidInterface
	}
	if _, exists := e.ifaces[cfg.Name]; exists {
		return ErrInterfaceExists
	}
	e.ifaces[cfg.Name] = &interfaceState{
		cfg:     cfg,
		changed: make(map[string]struct{}),
	}
	return nil
}

// AddConnectedRoute installs a directly connected prefix on ifName.
// Connected routes are advertised with RIP metric 1 and never time out.
func (e *Engine) AddConnectedRoute(prefix netip.Prefix, ifName string) error {
	e.mu.Lock()
	defer e.mu.Unlock()

	if _, ok := e.ifaces[ifName]; !ok {
		return ErrUnknownInterface
	}
	prefix, err := normalizePrefix(prefix)
	if err != nil {
		return err
	}

	now := e.clock.Now()
	key := prefix.String()
	existing := e.routes[key]
	e.routes[key] = &routeEntry{Route: Route{
		Prefix:    prefix,
		Metric:    1,
		IfName:    ifName,
		Source:    SourceConnected,
		State:     StateReachable,
		UpdatedAt: now,
	}}
	if existing == nil || existing.Metric != 1 || existing.Source != SourceConnected {
		e.markChangedLocked(key)
	}
	return nil
}

// Lookup returns a snapshot of the route for prefix. The prefix is
// normalized before the lookup.
func (e *Engine) Lookup(prefix netip.Prefix) (Route, bool) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	prefix = prefix.Masked()
	re, ok := e.routes[prefix.String()]
	if !ok {
		return Route{}, false
	}
	return re.Route, true
}

// Routes returns all routes sorted by prefix for deterministic inspection.
func (e *Engine) Routes() []Route {
	e.mu.RLock()
	defer e.mu.RUnlock()
	out := make([]Route, 0, len(e.routes))
	for _, re := range e.routes {
		out = append(out, re.Route)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Prefix.String() < out[j].Prefix.String() })
	return out
}
