package ripng

import (
	"net/netip"
	"testing"
	"time"
)

// node wraps one RIPng router with a virtual clock. Every node in a
// simulated topology shares the same clock so the whole network ages in
// lock-step.
type node struct {
	name   string
	engine *Engine
	clock  *VirtualClock
}

func newNode(t *testing.T, name string, clock *VirtualClock, ifaces ...InterfaceConfig) *node {
	t.Helper()
	engine, err := NewEngine(clock, int64(len(name)*7+1), DefaultTimers())
	if err != nil {
		t.Fatalf("node %s: %v", name, err)
	}
	for _, cfg := range ifaces {
		if err := engine.AddInterface(cfg); err != nil {
			t.Fatalf("node %s add iface: %v", name, err)
		}
	}
	return &node{name: name, engine: engine, clock: clock}
}

// send models one directed RIPng advertisement: the source node builds a
// full response on outIf and the destination processes it on inIf.
func send(t *testing.T, src, dst *node, outIf, inIf string, srcAddr netip.Addr) {
	t.Helper()
	msgs, err := src.engine.BuildFullResponse(outIf)
	if err != nil {
		t.Fatalf("%s build response: %v", src.name, err)
	}
	for _, m := range msgs {
		wire, err := m.Marshal()
		if err != nil {
			t.Fatalf("marshal: %v", err)
		}
		if _, err := dst.engine.HandleResponse(inIf, srcAddr, wire); err != nil {
			t.Fatalf("%s <- %s: %v", dst.name, src.name, err)
		}
	}
}

func routeMetric(t *testing.T, n *node, prefix netip.Prefix) (byte, RouteState, bool) {
	t.Helper()
	r, ok := n.engine.Lookup(prefix)
	if !ok {
		return 0, 0, false
	}
	return r.Metric, r.State, true
}

// TestCountToInfinityProtection runs a linear three-router topology
// R1 -- R2 -- R3 with a destination prefix connected to R3, breaks the
// R2-R3 link and verifies that:
//
//  1. poison reverse makes the loss propagate immediately instead of
//     oscillating through counting to infinity;
//  2. the unreachable prefix never resurrects once invalid (no ghost
//     routes);
//  3. after 180 s timeout + 120 s garbage collection the entry is
//     physically removed everywhere;
//  4. no metric above 16 ever appears and the prefix never flaps between
//     reachable and invalid during the whole simulation.
func TestCountToInfinityProtection(t *testing.T) {
	clock := NewVirtualClock()

	r1 := newNode(t, "r1", clock, InterfaceConfig{
		Name: "toR2", LinkLocal: ll(11), SplitHorizon: true, PoisonReverse: true,
	})
	r2 := newNode(t, "r2", clock,
		InterfaceConfig{Name: "toR1", LinkLocal: ll(21), SplitHorizon: true, PoisonReverse: true},
		InterfaceConfig{Name: "toR3", LinkLocal: ll(22), SplitHorizon: true, PoisonReverse: true},
	)
	r3 := newNode(t, "r3", clock, InterfaceConfig{
		Name: "toR2", LinkLocal: ll(31), SplitHorizon: true, PoisonReverse: true,
	})

	dest := mustPrefix(t, "2001:db8:d0::/64")
	if err := r3.engine.AddConnectedRoute(dest, "toR2"); err != nil {
		t.Fatal(err)
	}

	// Converge the topology with a few periodic update rounds.
	for round := 0; round < 3; round++ {
		send(t, r3, r2, "toR2", "toR3", ll(31))
		send(t, r2, r1, "toR1", "toR2", ll(21))
		send(t, r2, r3, "toR3", "toR2", ll(22))
		send(t, r1, r2, "toR2", "toR1", ll(11))
	}

	if metric, state, ok := routeMetric(t, r1, dest); !ok || state != StateReachable || metric > 16 {
		t.Fatalf("r1 did not converge on dest: metric=%d state=%d ok=%v", metric, state, ok)
	}
	r2Metric, r2State, _ := routeMetric(t, r2, dest)
	if r2State != StateReachable || r2Metric >= Infinity {
		t.Fatalf("r2 route wrong before failure: metric=%d state=%d", r2Metric, r2State)
	}

	// Verify poison reverse on the steady-state advertisement from r2 to r3.
	msgs, err := r2.engine.BuildFullResponse("toR3")
	if err != nil {
		t.Fatal(err)
	}
	pr, ok := findRoute(t, flatten(msgs), dest)
	if !ok || pr.Metric != Infinity {
		t.Fatalf("r2 must poison-reverse dest toward r3, got %+v ok=%v", pr, ok)
	}

	// Break the R2-R3 link. r3 stops advertising; emulate an explicit
	// unreachable announcement as the immediate failure signal.
	failureWire, _ := (&Message{
		Command: CommandResponse,
		Entries: []Entry{RouteRTE(dest, 0, Infinity)},
	}).Marshal()
	changed, err := r2.engine.HandleResponse("toR3", ll(31), failureWire)
	if err != nil {
		t.Fatalf("failure announcement: %v", err)
	}
	if len(changed) != 1 || changed[0] != dest {
		t.Fatalf("failure change = %v, want [%s]", changed, dest)
	}

	// r2 must immediately hold metric 16 for dest.
	metric, state, ok := routeMetric(t, r2, dest)
	if !ok || state != StateInvalid || metric != Infinity {
		t.Fatalf("r2 not invalidated immediately: metric=%d state=%d ok=%v", metric, state, ok)
	}

	// r2's next triggered update toward r1 carries the unreachable prefix.
	clock.Advance(DefaultTimers().TriggerMax)
	trig, err := r2.engine.DueTriggeredUpdates()
	if err != nil {
		t.Fatal(err)
	}
	var r1Trigger *TriggeredUpdate
	for i := range trig {
		if trig[i].IfName == "toR1" {
			r1Trigger = &trig[i]
		}
	}
	if r1Trigger == nil {
		t.Fatal("r2 produced no triggered update toward r1")
	}
	e, ok := findRoute(t, flatten(r1Trigger.Messages), dest)
	if !ok || e.Metric != Infinity {
		t.Fatalf("triggered update must carry metric 16, got %+v ok=%v", e, ok)
	}

	// Deliver it: r1 invalidates immediately rather than counting upward.
	for _, m := range r1Trigger.Messages {
		wire, _ := m.Marshal()
		if _, err := r1.engine.HandleResponse("toR2", ll(21), wire); err != nil {
			t.Fatal(err)
		}
	}
	metric, state, ok = routeMetric(t, r1, dest)
	if !ok || state != StateInvalid || metric != Infinity {
		t.Fatalf("r1 did not converge to unreachable: metric=%d state=%d ok=%v", metric, state, ok)
	}

	// Run the network for many update rounds with the link down. No node
	// may ever see a metric above 16 and the prefix must never flap back
	// to reachable (zero oscillation / zero ghost routes).
	for step := time.Duration(0); step < 310*time.Second; step += 5 * time.Second {
		clock.Advance(5 * time.Second)
		r1.engine.Tick()
		r2.engine.Tick()
		r3.engine.Tick()

		// Only the surviving r1-r2 link exchanges updates.
		send(t, r2, r1, "toR1", "toR2", ll(21))
		send(t, r1, r2, "toR2", "toR1", ll(11))

		for _, n := range []*node{r1, r2} {
			if r, ok := n.engine.Lookup(dest); ok {
				if r.Metric > Infinity {
					t.Fatalf("%s metric exceeded infinity: %d", n.name, r.Metric)
				}
				if r.State == StateReachable {
					t.Fatalf("%s ghost-resurrected dest at t=%s", n.name, clock.Now())
				}
			}
		}
	}

	// By 310 s the 180 s timeout (already invalid) and the 120 s garbage
	// collection have both elapsed: the prefix is physically gone.
	if _, _, ok := routeMetric(t, r1, dest); ok {
		t.Fatal("r1 still holds a ghost route after garbage collection")
	}
	if _, _, ok := routeMetric(t, r2, dest); ok {
		t.Fatal("r2 still holds a ghost route after garbage collection")
	}

	// A late stale update must not bring the deleted prefix back while the
	// gateway itself still claims it unreachable.
	if changed, err := r1.engine.HandleResponse("toR2", ll(21), failureWire); err != nil {
		t.Fatalf("stale metric-16: %v", err)
	} else if len(changed) != 0 {
		t.Fatalf("stale unreachable update mutated the table: %v", changed)
	}
	if _, _, ok := routeMetric(t, r1, dest); ok {
		t.Fatal("stale unreachable update reinstalled a ghost route")
	}
}

// TestNextHopInheritanceAcrossNetwork verifies that a Next-Hop RTE emitted
// by one router is inherited by the next router's routing decision and is
// reset to the originator when advertised on a different link.
func TestNextHopInheritanceAcrossNetwork(t *testing.T) {
	clock := NewVirtualClock()

	// Shared multi-access link between r1, r2 and the first-hop gateway nh.
	r1 := newNode(t, "r1", clock, InterfaceConfig{
		// Split horizon disabled: on a multi-access LAN r1 must relay the
		// learned prefix while preserving the gateway's Next-Hop RTE.
		Name: "lan", LinkLocal: ll(10),
	}, InterfaceConfig{
		Name: "wan", LinkLocal: ll(19), SplitHorizon: true,
	})
	r2 := newNode(t, "r2", clock, InterfaceConfig{
		Name: "lan", LinkLocal: ll(20), SplitHorizon: true,
	})

	prefix := mustPrefix(t, "2001:db8:b0::/64")
	gateway := ll(7)

	// r1 receives an update naming gateway (fe80::7) as the next hop.
	adv := &Message{
		Command: CommandResponse,
		Entries: []Entry{
			NextHopRTE(gateway),
			RouteRTE(prefix, 42, 2),
		},
	}
	wire, _ := adv.Marshal()
	if _, err := r1.engine.HandleResponse("lan", ll(1), wire); err != nil {
		t.Fatalf("r1 learn: %v", err)
	}
	r1Route, ok := r1.engine.Lookup(prefix)
	if !ok || r1Route.NextHop != gateway || r1Route.Metric != 3 || r1Route.Tag != 42 {
		t.Fatalf("r1 did not inherit next hop: %+v ok=%v", r1Route, ok)
	}

	// r1 advertises toward r2 on the same LAN link: the named link-local
	// next hop is valid there and must be preserved in a Next-Hop RTE.
	send(t, r1, r2, "lan", "lan", ll(10))
	r2Route, ok := r2.engine.Lookup(prefix)
	if !ok || r2Route.NextHop != gateway {
		t.Fatalf("r2 next hop = %+v ok=%v, want inherited %s", r2Route, ok, gateway)
	}

	// Out of r1's WAN interface (different link) the link-local next hop
	// must not leak: no Next-Hop RTE is emitted, originator scope applies.
	msgs, err := r1.engine.BuildFullResponse("wan")
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range flatten(msgs) {
		if e.Kind == KindNextHop {
			t.Fatalf("link-local next hop leaked onto the WAN link: %+v", e)
		}
	}
}
