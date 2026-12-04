package qos

import (
	"errors"
	"sync"
	"time"
)

// GCRA is the Generic Cell Rate Algorithm expressed in the virtual
// scheduling / theoretical arrival time (TAT) form, using only integer
// arithmetic with nanosecond time resolution.
//
// A packet with weight cost is conforming at time t when
//
//	t + tau >= TAT + (cost-1)*T
//
// where T is the emission interval (inverse of the rate) and tau is the
// burst tolerance. On a conforming packet the theoretical arrival time
// advances to max(t, TAT) + cost*T. There are no timers and no floating
// point state, so a long-lived instance never accumulates drift.
//
// A GCRA is safe for concurrent use: Peek takes a read lock while Allow
// takes a write lock. Note that a Peek followed by an Allow is two separate
// operations and is not atomic as a pair.
type GCRA struct {
	mu      sync.RWMutex
	t       int64 // emission interval T, nanoseconds per unit of cost
	tau     int64 // burst tolerance tau, nanoseconds
	tat     int64 // theoretical arrival time, nanoseconds
	started bool
}

// Decision is the result of a GCRA conformance evaluation.
type Decision struct {
	// Allowed reports whether the packet conforms to the traffic contract.
	Allowed bool
	// Remaining is the currently usable burst allowance expressed in
	// cost units (whole tokens), never negative. A value of zero means no
	// further burst capacity is available right now.
	Remaining int64
	// NextAllowed is the earliest absolute time (nanoseconds) at which a
	// packet of the requested cost would be conforming. It equals the
	// updated TAT when Allowed is true.
	NextAllowed int64
	// RetryAfter is the relative waiting time in nanoseconds until
	// NextAllowed; it is zero for an immediately conforming packet.
	RetryAfter int64
}

// NewGCRA builds a GCRA from its raw parameters. interval is the emission
// interval T in nanoseconds per unit of cost and must be positive; tolerance
// is the burst tolerance tau in nanoseconds and must be non-negative.
func NewGCRA(interval, tolerance int64) (*GCRA, error) {
	if interval <= 0 {
		return nil, errors.New("qos: GCRA emission interval must be positive")
	}
	if tolerance < 0 {
		return nil, errors.New("qos: GCRA burst tolerance must be non-negative")
	}
	return &GCRA{t: interval, tau: tolerance}, nil
}

// NewGCRAFromRate builds a GCRA for a sustainable rate of rate units per
// second (for example bytes or cells per second) and an integer burst size
// measured in cost units. The emission interval is ceil(1e9/rate) and the
// burst tolerance is burst*T, so an idle meter admits up to burst+1
// unit-weight packets back to back.
func NewGCRAFromRate(rate, burst int64) (*GCRA, error) {
	if rate <= 0 {
		return nil, errors.New("qos: GCRA rate must be positive")
	}
	if burst < 0 {
		return nil, errors.New("qos: GCRA burst size must be non-negative")
	}
	interval := ceilDiv(1_000_000_000, rate)
	tolerance := saturatingMul(burst, interval)
	return NewGCRA(interval, tolerance)
}

// Peek evaluates whether a packet of the given cost at time nowNs would
// conform, without modifying any state. A non-positive cost is always
// admitted and leaves the schedule untouched.
func (g *GCRA) Peek(nowNs, cost int64) Decision {
	if cost <= 0 {
		g.mu.RLock()
		remaining := g.burstTokens(nowNs)
		g.mu.RUnlock()
		return Decision{Allowed: true, Remaining: remaining, NextAllowed: nowNs}
	}
	g.mu.RLock()
	d := g.eval(nowNs, cost)
	g.mu.RUnlock()
	return d
}

// Allow evaluates and, when conforming, commits the packet by advancing TAT.
// A non-conforming packet leaves the state unchanged, which is the standard
// "tag or drop" GCRA behavior. A non-positive cost is always admitted
// without touching the schedule.
func (g *GCRA) Allow(nowNs, cost int64) Decision {
	if cost <= 0 {
		g.mu.RLock()
		remaining := g.burstTokens(nowNs)
		g.mu.RUnlock()
		return Decision{Allowed: true, Remaining: remaining, NextAllowed: nowNs}
	}
	g.mu.Lock()
	d := g.eval(nowNs, cost)
	if d.Allowed {
		g.tat = d.NextAllowed
		g.started = true
	}
	g.mu.Unlock()
	return d
}

// AllowNow is Allow driven by the wall clock; it exists for callers that do
// not wish to inject their own time source.
func (g *GCRA) AllowNow(cost int64) Decision {
	return g.Allow(time.Now().UnixNano(), cost)
}

// Reset returns the meter to its idle, never-used state at time nowNs.
func (g *GCRA) Reset(nowNs int64) {
	g.mu.Lock()
	g.tat = nowNs
	g.started = false
	g.mu.Unlock()
}

// T returns the emission interval in nanoseconds per cost unit.
func (g *GCRA) T() int64 { return g.t }

// Tau returns the burst tolerance in nanoseconds.
func (g *GCRA) Tau() int64 { return g.tau }

// TAT returns the current theoretical arrival time in nanoseconds. Before
// the first committed packet it tracks the last reset time.
func (g *GCRA) TAT() int64 {
	g.mu.RLock()
	v := g.tat
	g.mu.RUnlock()
	return v
}

// BurstTokens returns the whole number of unit-cost packets that could be
// admitted back to back at time nowNs, i.e. the remaining burst quota.
func (g *GCRA) BurstTokens(nowNs int64) int64 {
	g.mu.RLock()
	v := g.burstTokens(nowNs)
	g.mu.RUnlock()
	return v
}

// eval computes the conformance decision. Callers hold g.mu (read or write).
func (g *GCRA) eval(nowNs, cost int64) Decision {
	// Before the first arrival TAT is anchored to the current time so that
	// an idle fresh meter offers its full burst allowance.
	base := g.tat
	if !g.started {
		base = nowNs
	}

	// Theoretical arrival time of the last cell of this packet:
	// TAT + (cost-1)*T, clamped against int64 overflow.
	limit := saturatingAdd(base, saturatingMul(cost-1, g.t))
	allowed := nowNs+g.tau >= limit

	// On conformance the new TAT is max(now, TAT) + cost*T.
	ref := base
	if nowNs > ref {
		ref = nowNs
	}
	newTAT := saturatingAdd(ref, saturatingMul(cost, g.t))

	if !allowed {
		// Earliest conforming time is the admission threshold itself:
		// TAT + (cost-1)*T - tau. The state is not committed, so the
		// remaining quota is measured against the current effective TAT.
		return Decision{
			Allowed:     false,
			Remaining:   g.remainingAt(nowNs, base),
			NextAllowed: limit - g.tau,
			RetryAfter:  limit - g.tau - nowNs,
		}
	}

	return Decision{
		Allowed:     true,
		Remaining:   g.remainingAt(nowNs, newTAT),
		NextAllowed: newTAT,
		RetryAfter:  0,
	}
}

// burstTokens evaluates the remaining unit-cost burst quota at time nowNs.
func (g *GCRA) burstTokens(nowNs int64) int64 {
	base := g.tat
	if !g.started {
		base = nowNs
	}
	return g.remainingAt(nowNs, base)
}

// remainingAt returns how many unit-cost packets could still be admitted
// back to back at nowNs given an effective TAT of ref. Virtual backlog
// accumulates only while ref is in the future; an idle meter therefore
// reports exactly tau/T + 1 regardless of how long it has been idle.
func (g *GCRA) remainingAt(nowNs, ref int64) int64 {
	backlog := ref - nowNs
	if backlog < 0 {
		backlog = 0
	}
	headroom := g.tau - backlog
	if headroom < 0 {
		return 0
	}
	return headroom/g.t + 1
}

// ceilDiv returns ceil(a/b) for b > 0.
func ceilDiv(a, b int64) int64 {
	q := a / b
	if a%b != 0 {
		q++
	}
	return q
}

// saturatingMul multiplies two int64 values, clamping to the int64 range
// instead of wrapping on overflow.
func saturatingMul(a, b int64) int64 {
	if a == 0 || b == 0 {
		return 0
	}
	r := a * b
	if r/a != b {
		if (a < 0) != (b < 0) {
			return minInt64
		}
		return maxInt64
	}
	return r
}

// saturatingAdd adds two int64 values, clamping to the int64 range instead
// of wrapping on overflow.
func saturatingAdd(a, b int64) int64 {
	if b > 0 && a > maxInt64-b {
		return maxInt64
	}
	if b < 0 && a < minInt64-b {
		return minInt64
	}
	return a + b
}

const (
	maxInt64 = 1<<63 - 1
	minInt64 = -1 << 63
)
