package repqueue

import (
	"sort"
	"sync"
	"time"
)

// Clock is an injectable time source so timeout failover can be tested
// deterministically without real sleeps.
type Clock func() time.Time

// HeartbeatMonitor is a leader-local liveness helper for the SAC supervisor.
// It tracks the last heartbeat of registered consumers and reports those
// whose silence reaches Timeout. Expired consumers are passed to
// Kernel.ConsumerDown; the resulting replicated ConsumerDown command performs
// the ordered failover. Heartbeats themselves are not replicated commands
// (they are local liveness signals, just like TCP disconnect detection).
type HeartbeatMonitor struct {
	kernel  *Kernel
	timeout time.Duration
	now     Clock

	mu   sync.Mutex
	last map[string]time.Time
}

// NewHeartbeatMonitor creates a monitor. If now is nil, time.Now is used.
func NewHeartbeatMonitor(kernel *Kernel, timeout time.Duration, now Clock) *HeartbeatMonitor {
	if now == nil {
		now = time.Now
	}
	return &HeartbeatMonitor{
		kernel:  kernel,
		timeout: timeout,
		now:     now,
		last:    make(map[string]time.Time),
	}
}

// Track starts (re)tracking a consumer at the current clock time. Call it when
// a ConsumerUp command is proposed or a connection is established.
func (m *HeartbeatMonitor) Track(consumerID string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.last[consumerID] = m.now()
}

// Heartbeat records a liveness signal from a consumer.
func (m *HeartbeatMonitor) Heartbeat(consumerID string) {
	m.Track(consumerID)
}

// Untrack removes a consumer (e.g. after an explicit disconnect).
func (m *HeartbeatMonitor) Untrack(consumerID string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	delete(m.last, consumerID)
}

// Expire detects timed-out consumers in deterministic ID order and triggers
// Kernel.ConsumerDown for each. It returns the IDs that were successfully
// failed over. The caller may then call Kernel.Failover or Checkout on the
// elected standby to drive the seamless redispatch.
func (m *HeartbeatMonitor) Expire() []string {
	m.mu.Lock()
	now := m.now()
	var expired []string
	for id, seen := range m.last {
		if !seen.IsZero() && now.Sub(seen) >= m.timeout {
			expired = append(expired, id)
		}
	}
	m.mu.Unlock()
	sort.Strings(expired)

	var failed []string
	for _, id := range expired {
		if _, err := m.kernel.ConsumerDown(id); err == nil {
			failed = append(failed, id)
		}
		m.Untrack(id)
	}
	return failed
}
