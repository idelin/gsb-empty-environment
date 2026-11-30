package xdsclient

import (
	"fmt"
	"sort"
	"sync"
)

// Option customizes a Manager at construction time.
type Option func(*Manager)

// WithClock injects a Clock (use FakeClock in tests).
func WithClock(c Clock) Option {
	return func(m *Manager) { m.clock = c }
}

type entry struct {
	resource *Resource
	timer    Timer
	timerGen uint64
}

type resourceStore struct {
	active  map[string]*entry
	warming map[string]*entry
}

// subState tracks the subscription_state of one resource type: the explicit
// subscription set plus whether a wildcard ("") subscription is active.
type subState struct {
	wildcard bool
	explicit map[string]struct{}
}

// Manager is the thread-safe client-side xDS subscription manager. One
// Manager speaks one transport mode (SotW or Delta) across all four resource
// types; create two managers if both transports are needed simultaneously.
type Manager struct {
	mu   sync.RWMutex
	mode Mode

	stores map[ResourceType]*resourceStore
	subs   map[ResourceType]*subState

	// lastAckedVersion is the version_info of the last successful ACK per
	// type. A NACK must fall back to this value.
	lastAckedVersion map[ResourceType]string
	// lastNonce is the response_nonce of the most recent response per type;
	// every ACK and NACK must echo it.
	lastNonce map[ResourceType]string

	clock Clock
	stats Stats
}

// NewManager creates a Manager for the given transport mode.
func NewManager(mode Mode, opts ...Option) (*Manager, error) {
	if mode != ModeSotW && mode != ModeDelta {
		return nil, fmt.Errorf("xdsclient: invalid mode %v", mode)
	}
	m := &Manager{
		mode:             mode,
		stores:           make(map[ResourceType]*resourceStore, len(allTypes)),
		subs:             make(map[ResourceType]*subState, len(allTypes)),
		lastAckedVersion: make(map[ResourceType]string, len(allTypes)),
		lastNonce:        make(map[ResourceType]string, len(allTypes)),
		clock:            SystemClock{},
	}
	for _, t := range allTypes {
		m.stores[t] = &resourceStore{
			active:  map[string]*entry{},
			warming: map[string]*entry{},
		}
		m.subs[t] = &subState{explicit: map[string]struct{}{}}
	}
	for _, opt := range opts {
		opt(m)
	}
	if m.clock == nil {
		m.clock = SystemClock{}
	}
	return m, nil
}

// Mode reports the transport mode of the manager.
func (m *Manager) Mode() Mode { return m.mode }

// Subscribe adds resource names to the explicit subscription set. Passing the
// wildcard name ("") switches the type to wildcard mode instead. It is safe to
// call repeatedly; duplicate names are deduplicated.
func (m *Manager) Subscribe(t ResourceType, names ...string) error {
	if !validType(t) {
		return fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	sub := m.subs[t]
	for _, name := range names {
		if name == Wildcard {
			sub.wildcard = true
			continue
		}
		sub.explicit[name] = struct{}{}
	}
	return nil
}

// Unsubscribe removes explicit names. Passing the wildcard name ("") clears
// the wildcard flag. Unsubscribing a name drops every held version of it
// (active and warming) immediately, since the client no longer wants it.
func (m *Manager) Unsubscribe(t ResourceType, names ...string) error {
	if !validType(t) {
		return fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	sub := m.subs[t]
	for _, name := range names {
		if name == Wildcard {
			sub.wildcard = false
			continue
		}
		delete(sub.explicit, name)
		m.dropResource(t, name)
	}
	m.recomputeAll()
	return nil
}

// SetWildcard toggles wildcard ("") subscription for one resource type.
func (m *Manager) SetWildcard(t ResourceType, wildcard bool) error {
	if !validType(t) {
		return fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	m.subs[t].wildcard = wildcard
	return nil
}

// SubscriptionState reports the current subscription_state for a type.
func (m *Manager) SubscriptionState(t ResourceType) (wildcard bool, names []string, err error) {
	if !validType(t) {
		return false, nil, fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.RLock()
	defer m.mu.RUnlock()
	sub := m.subs[t]
	names = make([]string, 0, len(sub.explicit))
	for name := range sub.explicit {
		names = append(names, name)
	}
	sort.Strings(names)
	return sub.wildcard, names, nil
}

// VersionInfo returns the last successfully ACKed version_info for a type.
func (m *Manager) VersionInfo(t ResourceType) (string, error) {
	if !validType(t) {
		return "", fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.lastAckedVersion[t], nil
}

// Nonce returns the most recent response_nonce recorded for a type.
func (m *Manager) Nonce(t ResourceType) (string, error) {
	if !validType(t) {
		return "", fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.lastNonce[t], nil
}

// Stats returns a snapshot of the manager counters.
func (m *Manager) Stats() Stats {
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.stats
}

// OpenStreamRequest builds the first discovery request to send on a freshly
// opened stream.
//
// For SotW it carries resource_names and the last ACKed version (empty on a
// brand-new stream). For Delta it additionally carries
// initial_resource_versions covering every resource still held (active or
// warming), so the server can answer with only the delta and deletions.
func (m *Manager) OpenStreamRequest(t ResourceType) (*DiscoveryRequest, error) {
	if !validType(t) {
		return nil, fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.RLock()
	defer m.mu.RUnlock()
	sub := m.subs[t]
	req := &DiscoveryRequest{
		TypeURL:     t,
		Mode:        m.mode,
		Wildcard:    sub.wildcard,
		VersionInfo: m.lastAckedVersion[t],
	}
	if !sub.wildcard {
		req.Names = sortedKeys(sub.explicit)
	}
	if m.mode == ModeDelta {
		req.InitialResourceVersions = m.heldVersionsLocked(t)
	}
	return req, nil
}

// heldVersionsLocked maps every held resource (active and warming) to its
// current per-resource version. Caller holds m.mu.
func (m *Manager) heldVersionsLocked(t ResourceType) map[string]string {
	store := m.stores[t]
	out := make(map[string]string, len(store.active)+len(store.warming))
	for name, e := range store.active {
		out[name] = e.resource.Version
	}
	for name, e := range store.warming {
		out[name] = e.resource.Version
	}
	return out
}

func sortedKeys(set map[string]struct{}) []string {
	if len(set) == 0 {
		return nil
	}
	out := make([]string, 0, len(set))
	for k := range set {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}

func validType(t ResourceType) bool {
	switch t {
	case LDS, RDS, CDS, EDS:
		return true
	default:
		return false
	}
}
