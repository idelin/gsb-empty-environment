package pcp

import (
	"sync"
	"time"
)

// EpochClock produces the RFC 6887 Epoch Time as seconds since the current
// server state-generation start. Reset restarts the epoch at zero, which
// is the required server-restart/state-loss signal.
type EpochClock struct {
	mu   sync.Mutex
	now  func() time.Time
	boot time.Time
}

// NewEpochClock starts an epoch at the current wall clock.
func NewEpochClock() *EpochClock {
	return NewEpochClockWithNow(time.Now)
}

// NewEpochClockWithNow starts an injectable clock.
func NewEpochClockWithNow(now func() time.Time) *EpochClock {
	if now == nil {
		now = time.Now
	}
	current := now()
	return &EpochClock{now: now, boot: current}
}

// Current returns the epoch value for the clock's current time.
func (c *EpochClock) Current() uint32 {
	c.mu.Lock()
	defer c.mu.Unlock()
	elapsed := c.now().Sub(c.boot)
	if elapsed < 0 {
		elapsed = 0
	}
	seconds := uint64(elapsed / time.Second)
	if seconds > uint64(^uint32(0)) {
		return ^uint32(0)
	}
	return uint32(seconds)
}

// Reset starts a new state generation at Epoch Time zero.
func (c *EpochClock) Reset() {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.boot = c.now()
}

// EpochTracker is the client-side conservative epoch observer. A backward
// jump larger than the one-second clock skew tolerance indicates server
// restart or lost mapping state.
type EpochTracker struct {
	mu    sync.Mutex
	epoch uint32
	known bool
}

// NewEpochTracker creates an empty tracker.
func NewEpochTracker() *EpochTracker {
	return &EpochTracker{}
}

// Observe feeds an Epoch Time from a PCP response or ANNOUNCE. It returns
// true when the epoch regressed enough to require mapping resynchronization.
func (t *EpochTracker) Observe(epoch uint32) bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	if !t.known {
		t.epoch = epoch
		t.known = true
		return false
	}
	if epoch+1 < t.epoch {
		t.epoch = epoch
		return true
	}
	if epoch > t.epoch {
		t.epoch = epoch
	}
	return false
}

// Epoch returns the highest observed epoch.
func (t *EpochTracker) Epoch() uint32 {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.epoch
}

// Known reports whether at least one epoch has been observed.
func (t *EpochTracker) Known() bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.known
}

type assignedEndpoint struct {
	externalAddr Address
	externalPort uint16
}

// ClientSession stores the client's desired MAP/PEER requests and the
// last assigned external endpoints. After an epoch reset it can produce
// fast resynchronization requests that remind the restarted server of
// the previously assigned external ports.
type ClientSession struct {
	mu       sync.Mutex
	tracker  *EpochTracker
	desired  map[Nonce]*Message
	assigned map[Nonce]assignedEndpoint
}

// NewClientSession creates a client resynchronization session.
func NewClientSession() *ClientSession {
	return &ClientSession{
		tracker:  NewEpochTracker(),
		desired:  make(map[Nonce]*Message),
		assigned: make(map[Nonce]assignedEndpoint),
	}
}

// EpochTracker exposes the epoch state machine.
func (c *ClientSession) EpochTracker() *EpochTracker {
	return c.tracker
}

// Remember stores a request that represents a mapping the client wants
// to maintain. The message is deep-copied.
func (c *ClientSession) Remember(request *Message) {
	if request == nil {
		return
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	c.desired[request.Nonce] = request.Clone()
}

// Observe processes a response, updates epoch state, and records the
// assigned external endpoint on success. It returns true when a restart
// resynchronization is required.
func (c *ClientSession) Observe(response *Message) bool {
	if response == nil {
		return false
	}
	reset := c.tracker.Observe(response.EpochTime)
	if response.Response && response.ResultCode == ResultSuccess &&
		(response.Opcode == OpMap || response.Opcode == OpPeer) {
		c.mu.Lock()
		c.assigned[response.Nonce] = assignedEndpoint{
			externalAddr: response.ExternalIP,
			externalPort: response.ExternalPort,
		}
		c.mu.Unlock()
	}
	return reset
}

// ResyncRequests returns fresh clones of all remembered requests. The
// suggested external endpoint is updated to the last assigned endpoint so
// a restarted server can preferentially restore the same mapping.
func (c *ClientSession) ResyncRequests() []*Message {
	c.mu.Lock()
	defer c.mu.Unlock()
	requests := make([]*Message, 0, len(c.desired))
	for nonce, request := range c.desired {
		clone := request.Clone()
		if assigned, ok := c.assigned[nonce]; ok {
			clone.ExternalPort = assigned.externalPort
			clone.ExternalIP = assigned.externalAddr
		}
		requests = append(requests, clone)
	}
	return requests
}

// Forget removes a remembered mapping, typically after a successful
// explicit Lifetime=0 deletion.
func (c *ClientSession) Forget(nonce Nonce) {
	c.mu.Lock()
	defer c.mu.Unlock()
	delete(c.desired, nonce)
	delete(c.assigned, nonce)
}
