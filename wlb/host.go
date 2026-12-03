package wlb

import (
	"math"
	"sync/atomic"
	"time"
)

// HostState is the slow-start / health state machine state of a Host.
type HostState int32

const (
	// StateUnhealthy means the host is excluded from picks unless its
	// priority level is in panic mode.
	StateUnhealthy HostState = iota
	// StateWarming means the host is healthy but inside its slow-start
	// window, so its effective weight is still ramping up.
	StateWarming
	// StateActive means the host is healthy and past its slow-start window.
	StateActive
)

func (s HostState) String() string {
	switch s {
	case StateWarming:
		return "warming"
	case StateActive:
		return "active"
	default:
		return "unhealthy"
	}
}

// Host is a single upstream endpoint. The zero value is not usable; create
// hosts with NewHost and register them with Balancer.AddHost.
type Host struct {
	addr     string
	priority uint32

	weightBits atomic.Uint64 // math.Float64bits of the configured weight
	active     atomic.Int64  // in-flight requests, lock-free tracking
	state      atomic.Int32  // HostState
	warmStart  atomic.Int64  // unix nano of the current slow-start window

	slowStart SlowStartConfig
	now       func() time.Time
}

// NewHost creates a host with the given address, priority level (0 is the
// highest) and static weight. The host starts unhealthy; call
// Balancer.MarkHealthy once its health check passes.
func NewHost(addr string, priority uint32, weight float64) *Host {
	h := &Host{addr: addr, priority: priority, now: time.Now}
	h.SetWeight(weight)
	return h
}

// Addr returns the host address.
func (h *Host) Addr() string { return h.addr }

// Priority returns the host priority level.
func (h *Host) Priority() uint32 { return h.priority }

// Weight returns the configured static weight.
func (h *Host) Weight() float64 {
	return math.Float64frombits(h.weightBits.Load())
}

// SetWeight updates the static weight. Values <= 0 are clamped to a tiny
// epsilon so the host can still be drained without division by zero.
func (h *Host) SetWeight(w float64) {
	if w <= 0 {
		w = 1e-9
	}
	h.weightBits.Store(math.Float64bits(w))
}

// Active returns the current number of in-flight requests on the host.
func (h *Host) Active() int64 { return h.active.Load() }

// State returns the current state-machine state.
func (h *Host) State() HostState { return HostState(h.state.Load()) }

// Healthy reports whether the host is usable without panic mode, i.e. it is
// warming or fully active.
func (h *Host) Healthy() bool { return h.State() != StateUnhealthy }

// EffectiveWeight returns the weight the balancer should use right now:
// the static weight scaled down by the slow-start ramp while the host is
// inside its warm-up window.
func (h *Host) EffectiveWeight() float64 {
	w := h.Weight()
	if HostState(h.state.Load()) != StateWarming {
		return w
	}
	ss := h.slowStart
	if ss.Window <= 0 {
		return w
	}
	elapsed := h.now().Sub(time.Unix(0, h.warmStart.Load()))
	if elapsed >= ss.Window {
		// Window expired: lazily graduate to fully active.
		h.state.CompareAndSwap(int32(StateWarming), int32(StateActive))
		return w
	}
	if elapsed < 0 {
		elapsed = 0
	}
	factor := math.Pow(float64(elapsed)/float64(ss.Window), 1/ss.Aggression)
	if floor := ss.MinWeightPercent / 100; factor < floor {
		factor = floor
	}
	if factor > 1 {
		factor = 1
	}
	return w * factor
}

// ResetSlowStart restarts the slow-start window for a healthy host. Use it
// when the connection to the host drops and re-establishes, so a
// reconnected cold instance is not stamped by the thundering herd.
func (h *Host) ResetSlowStart() {
	if h.slowStart.Window <= 0 {
		return
	}
	for {
		st := h.State()
		if st == StateUnhealthy {
			return
		}
		h.warmStart.Store(h.now().UnixNano())
		if h.state.CompareAndSwap(int32(st), int32(StateWarming)) {
			return
		}
	}
}
