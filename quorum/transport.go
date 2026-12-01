package quorum

import (
	"math/rand"
)

// Packet is one network message (request or response) in the simulation.
type Packet struct {
	// Seq is the cluster-wide packet ordering number.
	Seq uint64
	// From is the sender node.
	From NodeID
	// To is the destination node.
	To NodeID

	// Req is set for request packets.
	Req *Request
	// Resp is set for response packets.
	Resp *Response

	// BornAt is the logical tick at which the packet was sent.
	BornAt int64
	// DeliverAt is the scheduled delivery tick.
	DeliverAt int64
}

// FaultPolicy configures the deterministic fault-injecting transport. The
// same fixed Seed and call sequence always produce the same fault timeline.
type FaultPolicy struct {
	// Seed drives the deterministic delay/loss RNG.
	Seed int64
	// MinDelay/MaxDelay bound uniform delivery latency in logical ticks.
	// A range of [0,0] delivers immediately (cascading same-tick events).
	MinDelay int64
	MaxDelay int64
	// DropChance drops each packet independently via the seeded RNG.
	DropChance float64

	// DropIf is a scripted deterministic drop predicate evaluated first.
	DropIf func(p *Packet) bool
	// HoldIf parks matching packets; they stay out of the event queue until
	// Cluster.ReleaseHeld is called, modelling messages trapped in a link.
	HoldIf func(p *Packet) bool
	// Partition drops packets whose directed endpoints match. Messages
	// already scheduled for delivery are unaffected (in-flight messages).
	Partition func(from, to NodeID) bool
	// LinkDelay overrides the latency range for a directed link.
	LinkDelay func(from, to NodeID) (minDelay, maxDelay int64, ok bool)
	// Corrupt may mutate a packet right before scheduling delivery.
	Corrupt func(p *Packet)
}

// FaultTransport is the fault-injecting Transport abstraction. It applies
// loss, reordering (via randomized delays), partitions, latency and holds,
// and schedules delivery through the Cluster event loop.
type FaultTransport struct {
	policy   FaultPolicy
	rng      *rand.Rand
	schedule func(at int64, p *Packet)

	held      []*Packet
	Sent      int64
	Dropped   int64
	Held      int64
	Delivered int64
}

// Transport abstracts point-to-point packet delivery between replicas.
// FaultTransport is the deterministic fault-injecting implementation used
// by the simulator; a production transport (TCP/Unix socket/...) can
// implement the same Send contract and drive Node.HandleRequest.
type Transport interface {
	Send(p *Packet)
}

var _ Transport = (*FaultTransport)(nil)

func newFaultTransport(policy FaultPolicy, schedule func(at int64, p *Packet)) *FaultTransport {
	seed := policy.Seed
	if seed == 0 {
		seed = 1
	}
	return &FaultTransport{
		policy:   policy,
		rng:      rand.New(rand.NewSource(seed)),
		schedule: schedule,
	}
}

// SetPolicy replaces the fault policy (used by test scenario controls).
func (t *FaultTransport) SetPolicy(policy FaultPolicy) {
	t.policy = policy
}

// Send injects a packet, applying the configured fault rules.
func (t *FaultTransport) Send(p *Packet) {
	t.Sent++
	pol := t.policy

	if pol.DropIf != nil && pol.DropIf(p) {
		t.Dropped++
		return
	}
	if pol.Partition != nil && pol.Partition(p.From, p.To) {
		t.Dropped++
		return
	}
	if pol.HoldIf != nil && pol.HoldIf(p) {
		t.held = append(t.held, p)
		t.Held++
		return
	}
	if pol.DropChance > 0 && t.rng.Float64() < pol.DropChance {
		t.Dropped++
		return
	}

	minDelay, maxDelay := pol.MinDelay, pol.MaxDelay
	if pol.LinkDelay != nil {
		if lo, hi, ok := pol.LinkDelay(p.From, p.To); ok {
			minDelay, maxDelay = lo, hi
		}
	}
	if maxDelay < minDelay {
		maxDelay = minDelay
	}
	var delay int64
	if maxDelay > minDelay {
		delay = minDelay + t.rng.Int63n(maxDelay-minDelay+1)
	} else {
		delay = minDelay
	}
	if pol.Corrupt != nil {
		pol.Corrupt(p)
	}

	at := p.BornAt + delay
	p.DeliverAt = at
	t.Delivered++
	t.schedule(at, p)
}

// ReleaseHeld schedules all held packets for immediate delivery at now.
func (t *FaultTransport) ReleaseHeld(now int64) []*Packet {
	held := t.held
	t.held = nil
	for _, p := range held {
		p.DeliverAt = now
		t.schedule(now, p)
	}
	return held
}

// HeldCount returns the number of packets currently parked.
func (t *FaultTransport) HeldCount() int { return len(t.held) }
