// Package sim provides a deterministic discrete-event network for testing the
// SWIM engine without real sockets or wall-clock sleeps.
package sim

import (
	"math/rand"
	"sort"
	"time"

	"prescreen.local/ps-627e9fc3d1/swim"
)

// Clock is a mutable virtual clock.
type Clock struct {
	t time.Time
}

// NewClock creates a clock at start.
func NewClock(start time.Time) *Clock { return &Clock{t: start} }

// Now implements swim.Clock.
func (c *Clock) Now() time.Time { return c.t }

// Advance moves the clock forward.
func (c *Clock) Advance(d time.Duration) { c.t = c.t.Add(d) }

type networkEvent struct {
	at  time.Time
	msg *swim.Message
}

// Network is an in-process discrete-event transport. It implements
// swim.Transport. Messages are delivered to the destination Engine's inbox at
// their scheduled arrival time.
type Network struct {
	clock   *Clock
	rng     *rand.Rand
	latency time.Duration
	jitter  time.Duration
	loss    float64

	nodes   map[string]*swim.Engine
	events  []networkEvent
	blocked map[string]map[string]bool
}

// NewNetwork creates a network with deterministic RNG and 2ms base latency.
func NewNetwork(clock *Clock, seed int64) *Network {
	return &Network{
		clock:   clock,
		rng:     rand.New(rand.NewSource(seed)),
		latency: 2 * time.Millisecond,
		nodes:   make(map[string]*swim.Engine),
		blocked: make(map[string]map[string]bool),
	}
}

// SetLatency configures fixed one-way latency.
func (n *Network) SetLatency(d time.Duration) { n.latency = d }

// SetJitter configures uniform random added latency in [0,d].
func (n *Network) SetJitter(d time.Duration) { n.jitter = d }

// SetLoss configures an independent drop probability in [0,1].
func (n *Network) SetLoss(probability float64) { n.loss = probability }

// Add registers an engine and installs the network as its transport.
func (n *Network) Add(engine *swim.Engine) {
	n.nodes[engine.ID()] = engine
	engine.SetTransport(n)
}

// Send implements swim.Transport.
func (n *Network) Send(msg *swim.Message) error {
	if msg == nil {
		return nil
	}
	if n.isBlocked(msg.From, msg.To) {
		return nil
	}
	delay := n.latency
	if n.jitter > 0 {
		delay += time.Duration(n.rng.Int63n(int64(n.jitter) + 1))
	}
	if n.loss > 0 && n.rng.Float64() < n.loss {
		return nil
	}
	n.events = append(n.events, networkEvent{
		at:  n.clock.Now().Add(delay),
		msg: msg,
	})
	return nil
}

// Pump delivers all events due at or before now.
func (n *Network) Pump(now time.Time) {
	sort.SliceStable(n.events, func(i, j int) bool {
		return n.events[i].at.Before(n.events[j].at)
	})
	future := make([]networkEvent, 0, len(n.events))
	due := make([]networkEvent, 0)
	for _, event := range n.events {
		if event.at.After(now) {
			future = append(future, event)
		} else {
			due = append(due, event)
		}
	}
	n.events = future
	for _, event := range due {
		destination := n.nodes[event.msg.To]
		if destination != nil {
			destination.EnqueueAt(event.msg, event.at)
		}
	}
}

// SetPartition blocks or heals both directions between two node IDs.
func (n *Network) SetPartition(a, b string, blocked bool) {
	n.setDirection(a, b, blocked)
	n.setDirection(b, a, blocked)
}

// Blocked reports whether one directed edge is blocked.
func (n *Network) Blocked(from, to string) bool {
	return n.isBlocked(from, to)
}

// PendingEvents returns the number of scheduled messages.
func (n *Network) PendingEvents() int { return len(n.events) }

func (n *Network) setDirection(from, to string, blocked bool) {
	edges, ok := n.blocked[from]
	if !ok {
		edges = make(map[string]bool)
		n.blocked[from] = edges
	}
	edges[to] = blocked
}

func (n *Network) isBlocked(from, to string) bool {
	if edges, ok := n.blocked[from]; ok {
		return edges[to]
	}
	return false
}

// World bundles a clock, network, engines and a fixed simulation tick.
type World struct {
	Clock  *Clock
	Net    *Network
	Nodes  map[string]*swim.Engine
	Order  []string
	Paused map[string]bool
	Step   time.Duration
}

// NewWorld creates a world starting at a fixed timestamp.
func NewWorld(seed int64) *World {
	clock := NewClock(time.Unix(1700000000, 0))
	return &World{
		Clock:  clock,
		Net:    NewNetwork(clock, seed),
		Nodes:  make(map[string]*swim.Engine),
		Paused: make(map[string]bool),
		Step:   time.Millisecond,
	}
}

// AddNode constructs an engine with the world clock and registers it. If cfg
// has no RNG, a deterministic per-node source is derived from seed.
func (w *World) AddNode(id string, cfg swim.Config, seed int64) (*swim.Engine, error) {
	cfg.SelfID = id
	cfg.Clock = w.Clock
	if cfg.RNG == nil {
		cfg.RNG = rand.New(rand.NewSource(seed))
	}
	engine, err := swim.New(cfg)
	if err != nil {
		return nil, err
	}
	w.Nodes[id] = engine
	w.Order = append(w.Order, id)
	w.Net.Add(engine)
	return engine, nil
}

// AddMeshPeers adds every other world node as a configured peer.
func (w *World) AddMeshPeers() {
	for _, id := range w.Order {
		for _, other := range w.Order {
			if id != other {
				w.Nodes[id].AddPeer(other)
			}
		}
	}
}

// Boot performs one Step at the initial time so probe rounds start immediately.
func (w *World) Boot() {
	now := w.Clock.Now()
	for _, id := range w.Order {
		if !w.Paused[id] {
			w.Nodes[id].Step(now)
		}
	}
}

// Tick advances one fixed step, delivers network events and steps every
// non-paused node. Paused nodes still receive mail in their inbox.
func (w *World) Tick() {
	w.Clock.Advance(w.Step)
	now := w.Clock.Now()
	w.Net.Pump(now)
	for _, id := range w.Order {
		if !w.Paused[id] {
			w.Nodes[id].Step(now)
		}
	}
}

// Run advances for d in fixed ticks.
func (w *World) Run(d time.Duration) {
	steps := int(d / w.Step)
	for i := 0; i < steps; i++ {
		w.Tick()
	}
}

// RunUntil runs until predicate returns true or max elapses.
func (w *World) RunUntil(predicate func(now time.Time) bool, max time.Duration) bool {
	deadline := w.Clock.Now().Add(max)
	for w.Clock.Now().Before(deadline) {
		w.Tick()
		if predicate(w.Clock.Now()) {
			return true
		}
	}
	return predicate(w.Clock.Now())
}

// Pause stops calling Step for id while retaining network delivery.
func (w *World) Pause(id string) { w.Paused[id] = true }

// Resume allows Step calls again.
func (w *World) Resume(id string) { w.Paused[id] = false }

// StepNode manually steps one node at the current virtual time.
func (w *World) StepNode(id string) []swim.Event {
	return w.Nodes[id].Step(w.Clock.Now())
}

// AdvanceOnly advances clock and pumps network without stepping engines.
func (w *World) AdvanceOnly(d time.Duration) {
	w.Clock.Advance(d)
	w.Net.Pump(w.Clock.Now())
}
