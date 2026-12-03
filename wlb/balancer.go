package wlb

import (
	"math"
	"math/rand/v2"
	"sync"
	"sync/atomic"
)

// priorityLane holds the hosts of one priority level plus a lock-free
// healthy counter so panic checks are O(1).
type priorityLane struct {
	hosts   []*Host
	healthy atomic.Int64
}

// Balancer is a weighted least-request P2C load balancer with slow start,
// panic threshold and priority-level spillover. It is safe for concurrent
// use.
type Balancer struct {
	cfg Config

	mu    sync.RWMutex
	lanes []*priorityLane // indexed by priority level
}

// NewBalancer creates a Balancer with the given configuration.
func NewBalancer(cfg Config) *Balancer {
	return &Balancer{cfg: cfg.withDefaults()}
}

// AddHost registers a host. Hosts start unhealthy and must be marked
// healthy with MarkHealthy to receive traffic.
func (b *Balancer) AddHost(h *Host) {
	b.mu.Lock()
	defer b.mu.Unlock()
	for len(b.lanes) <= int(h.priority) {
		b.lanes = append(b.lanes, &priorityLane{})
	}
	h.slowStart = b.cfg.SlowStart
	h.now = b.cfg.Now
	lane := b.lanes[h.priority]
	lane.hosts = append(lane.hosts, h)
	if h.Healthy() {
		lane.healthy.Add(1)
	}
}

// RemoveHost deregisters the host with the given address, if present.
func (b *Balancer) RemoveHost(addr string) {
	b.mu.Lock()
	defer b.mu.Unlock()
	for _, lane := range b.lanes {
		for i, h := range lane.hosts {
			if h.addr != addr {
				continue
			}
			lane.hosts = append(lane.hosts[:i], lane.hosts[i+1:]...)
			if h.Healthy() {
				lane.healthy.Add(-1)
			}
			return
		}
	}
}

// MarkHealthy transitions a host to healthy. If slow start is configured
// the host (re)enters its warm-up window; a host recovering from an
// unhealthy spell therefore restarts the ramp, which is what protects
// freshly recovered instances from the thundering herd.
func (b *Balancer) MarkHealthy(h *Host) {
	target := int32(StateActive)
	if b.cfg.SlowStart.Window > 0 {
		target = int32(StateWarming)
		h.warmStart.Store(b.cfg.Now().UnixNano())
	}
	if h.state.CompareAndSwap(int32(StateUnhealthy), target) {
		b.laneOf(h.priority).healthy.Add(1)
	}
}

// MarkUnhealthy transitions a host out of rotation until it recovers.
func (b *Balancer) MarkUnhealthy(h *Host) {
	for {
		st := h.state.Load()
		if st == int32(StateUnhealthy) {
			return
		}
		if h.state.CompareAndSwap(st, int32(StateUnhealthy)) {
			b.laneOf(h.priority).healthy.Add(-1)
			return
		}
	}
}

func (b *Balancer) laneOf(priority uint32) *priorityLane {
	b.mu.RLock()
	defer b.mu.RUnlock()
	if int(priority) >= len(b.lanes) {
		// Should not happen for hosts added via AddHost; be defensive.
		return &priorityLane{}
	}
	return b.lanes[priority]
}

// InPanic reports whether the given priority level is currently in panic
// mode (healthy percentage below the configured threshold).
func (b *Balancer) InPanic(priority uint32) bool {
	b.mu.RLock()
	defer b.mu.RUnlock()
	if int(priority) >= len(b.lanes) || len(b.lanes[priority].hosts) == 0 {
		return false
	}
	lane := b.lanes[priority]
	pct := float64(lane.healthy.Load()) / float64(len(lane.hosts)) * 100
	return pct < b.cfg.PanicThreshold
}

// Pick selects a host and returns it together with a release function.
// The host's in-flight counter is incremented before Pick returns; call the
// release function exactly once when the request finishes. The release
// function is idempotent. Pick returns (nil, nil) when no host is
// registered.
func (b *Balancer) Pick() (*Host, func()) {
	b.mu.RLock()
	lane, panicMode := b.chooseLaneLocked()
	var h *Host
	if lane != nil {
		h = b.pickHost(lane, panicMode)
	}
	b.mu.RUnlock()
	if h == nil {
		return nil, nil
	}
	h.active.Add(1)
	var released int32
	return h, func() {
		if atomic.CompareAndSwapInt32(&released, 0, 1) {
			h.active.Add(-1)
		}
	}
}

// chooseLaneLocked selects a priority level according to the per-level
// traffic shares derived from health and the overprovisioning factor, and
// reports whether that level is in panic mode.
func (b *Balancer) chooseLaneLocked() (*priorityLane, bool) {
	var total float64
	loads := make([]float64, len(b.lanes))
	for i, lane := range b.lanes {
		if len(lane.hosts) == 0 {
			continue
		}
		avail := float64(lane.healthy.Load()) / float64(len(lane.hosts)) * 100
		avail *= b.cfg.OverprovisioningFactor
		if avail > 100 {
			avail = 100
		}
		loads[i] = avail
		total += avail
	}
	if total <= 0 {
		// No healthy hosts anywhere: fall back to a uniform choice among
		// non-empty levels; panic mode will admit their unhealthy hosts.
		var nonEmpty []*priorityLane
		for _, lane := range b.lanes {
			if len(lane.hosts) > 0 {
				nonEmpty = append(nonEmpty, lane)
			}
		}
		if len(nonEmpty) == 0 {
			return nil, false
		}
		return nonEmpty[rand.IntN(len(nonEmpty))], true
	}
	r := rand.Float64() * total
	for i, load := range loads {
		if load <= 0 {
			continue
		}
		if r -= load; r <= 0 {
			lane := b.lanes[i]
			pct := float64(lane.healthy.Load()) / float64(len(lane.hosts)) * 100
			return lane, pct < b.cfg.PanicThreshold
		}
	}
	// Rounding guard: return the last non-empty lane.
	for i := len(b.lanes) - 1; i >= 0; i-- {
		if len(b.lanes[i].hosts) > 0 {
			return b.lanes[i], true
		}
	}
	return nil, false
}

// pickHost runs the power-of-N-choices least-request selection over the
// lane's candidate hosts.
func (b *Balancer) pickHost(lane *priorityLane, panicMode bool) *Host {
	candidates := lane.hosts
	if !panicMode && lane.healthy.Load() < int64(len(lane.hosts)) {
		filtered := make([]*Host, 0, lane.healthy.Load())
		for _, h := range lane.hosts {
			if h.Healthy() {
				filtered = append(filtered, h)
			}
		}
		candidates = filtered
	}
	n := len(candidates)
	if n == 0 {
		return nil
	}
	k := b.cfg.ChoiceCount
	if k > n {
		k = n
	}
	var best *Host
	bestScore := math.Inf(1)
	seen := make(map[int]struct{}, k)
	for len(seen) < k {
		idx := rand.IntN(n)
		if _, dup := seen[idx]; dup {
			continue
		}
		seen[idx] = struct{}{}
		h := candidates[idx]
		score := float64(h.active.Load()) / math.Pow(h.EffectiveWeight(), b.cfg.WeightBias)
		// Random tie-break keeps equal-weight candidates unbiased.
		if best == nil || score < bestScore || (score == bestScore && rand.IntN(2) == 0) {
			best, bestScore = h, score
		}
	}
	return best
}
