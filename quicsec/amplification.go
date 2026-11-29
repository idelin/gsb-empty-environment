package quicsec

import (
	"errors"
	"net/netip"
	"sync"
)

// AmplificationLimit is the hard anti-amplification multiplier from
// RFC 9000 section 8.1.4: while the peer address is not yet validated, the
// bytes sent must not exceed three times the bytes received.
const AmplificationLimit = 3

// ErrAmplificationLimit is returned when a send would make the cumulative
// outgoing bytes exceed AmplificationLimit times the cumulative received
// bytes.
var ErrAmplificationLimit = errors.New("quicsec: anti-amplification 3x hard limit exceeded")

// ErrConnectionLimit is returned when a per-peer connection cap is reached.
var ErrConnectionLimit = errors.New("quicsec: per-peer connection limit reached")

// Limiter tracks cumulative inbound and outbound byte counters for one peer
// address. Before address validation every CanSend/Reserve call enforces the
// RFC 9000 section 8.1.4 hard 3x budget. After Validate is called all sends
// are permitted, matching the rule that validation removes the limit.
// The zero value is not usable; use NewLimiter.
type Limiter struct {
	mu        sync.Mutex
	inbound   uint64
	outbound  uint64
	validated bool
}

// NewLimiter creates an unvalidated peer limiter.
func NewLimiter() *Limiter { return &Limiter{} }

// ObserveIncoming accounts for n bytes received from the peer. Every UDP
// datagram arriving on an unvalidated path must be reported here, including
// ones that later fail parsing.
func (l *Limiter) ObserveIncoming(n int) {
	if n < 0 {
		return
	}
	l.mu.Lock()
	l.inbound += uint64(n)
	l.mu.Unlock()
}

func (l *Limiter) budgetLocked() uint64 {
	return l.inbound * AmplificationLimit
}

// CanSend reports whether n outbound bytes still fit inside the 3x budget
// without recording them. Once the peer is validated it always returns true.
func (l *Limiter) CanSend(n int) bool {
	if n < 0 {
		return false
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.validated {
		return true
	}
	return l.outbound+uint64(n) <= l.budgetLocked()
}

// Reserve checks and atomically accounts n outbound bytes. It returns
// ErrAmplificationLimit and leaves the counters untouched when the send
// would breach the hard 3x limit. With zero inbound traffic nothing can be
// sent until the first datagram is observed.
func (l *Limiter) Reserve(n int) error {
	if n < 0 {
		return ErrAmplificationLimit
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.validated {
		l.outbound += uint64(n)
		return nil
	}
	if l.outbound+uint64(n) > l.budgetLocked() {
		return ErrAmplificationLimit
	}
	l.outbound += uint64(n)
	return nil
}

// Validate marks the peer address as validated, removing the
// anti-amplification restriction (RFC 9000 section 8.1.4).
func (l *Limiter) Validate() {
	l.mu.Lock()
	l.validated = true
	l.mu.Unlock()
}

// Validated reports the current validation state.
func (l *Limiter) Validated() bool {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.validated
}

// Stats returns the cumulative byte counters and validation state.
func (l *Limiter) Stats() (inbound, outbound uint64, validated bool) {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.inbound, l.outbound, l.validated
}

// Registry is a concurrency-safe table of per-peer limiters and connection
// counts for the gateway data plane. It is safe for concurrent use by many
// packet-processing goroutines.
type Registry struct {
	mu          sync.Mutex
	limiters    map[netip.Addr]*Limiter
	connections map[netip.Addr]int
}

// NewRegistry creates an empty registry.
func NewRegistry() *Registry {
	return &Registry{
		limiters:    make(map[netip.Addr]*Limiter),
		connections: make(map[netip.Addr]int),
	}
}

// LimiterFor returns the limiter associated with addr, creating one on first
// sight. The returned pointer remains owned by the registry; callers must
// not store assumptions about its lifetime across DeletePeer calls.
func (r *Registry) LimiterFor(addr netip.Addr) *Limiter {
	r.mu.Lock()
	defer r.mu.Unlock()
	l, ok := r.limiters[addr]
	if !ok {
		l = NewLimiter()
		r.limiters[addr] = l
	}
	return l
}

// AddConnection increments the connection count for addr and returns the new
// total. A non-positive limit is treated as unlimited.
func (r *Registry) AddConnection(addr netip.Addr, limit int) (int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	cur := r.connections[addr]
	if limit > 0 && cur >= limit {
		return cur, ErrConnectionLimit
	}
	cur++
	r.connections[addr] = cur
	return cur, nil
}

// RemoveConnection decrements the connection count for addr, never going
// below zero, and returns the remaining count.
func (r *Registry) RemoveConnection(addr netip.Addr) int {
	r.mu.Lock()
	defer r.mu.Unlock()
	cur := r.connections[addr]
	if cur <= 0 {
		r.connections[addr] = 0
		return 0
	}
	cur--
	r.connections[addr] = cur
	return cur
}

// Connections reports the current connection count for addr.
func (r *Registry) Connections(addr netip.Addr) int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.connections[addr]
}

// TotalConnections reports the aggregate connection count across all peers.
func (r *Registry) TotalConnections() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	total := 0
	for _, n := range r.connections {
		total += n
	}
	return total
}

// DeletePeer removes all state associated with addr.
func (r *Registry) DeletePeer(addr netip.Addr) {
	r.mu.Lock()
	defer r.mu.Unlock()
	delete(r.limiters, addr)
	delete(r.connections, addr)
}

// Len reports how many distinct peers currently have state.
func (r *Registry) Len() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.limiters)
}
