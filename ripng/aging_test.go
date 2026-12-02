package ripng

import (
	"testing"
	"time"
)

func newTestEngine(t *testing.T, seed int64) (*Engine, *VirtualClock) {
	t.Helper()
	clock := NewVirtualClock()
	engine, err := NewEngine(clock, seed, DefaultTimers())
	if err != nil {
		t.Fatalf("new engine: %v", err)
	}
	if err := engine.AddInterface(InterfaceConfig{
		Name:         "eth0",
		LinkLocal:    ll(100),
		SplitHorizon: true,
	}); err != nil {
		t.Fatalf("add interface: %v", err)
	}
	return engine, clock
}

func responseWire(t *testing.T, entries ...Entry) []byte {
	t.Helper()
	wire, err := (&Message{Command: CommandResponse, Entries: entries}).Marshal()
	if err != nil {
		t.Fatalf("marshal response: %v", err)
	}
	return wire
}

func TestTimeoutThenGarbageCollection(t *testing.T) {
	engine, clock := newTestEngine(t, 1)
	prefix := mustPrefix(t, "2001:db8:dead::/48")

	wire := responseWire(t, RouteRTE(prefix, 9, 4))
	changed, err := engine.HandleResponse("eth0", ll(1), wire)
	if err != nil {
		t.Fatalf("handle response: %v", err)
	}
	if len(changed) != 1 {
		t.Fatalf("changed = %v, want one prefix", changed)
	}

	route, ok := engine.Lookup(prefix)
	if !ok || route.Metric != 5 || route.State != StateReachable {
		t.Fatalf("learned route mismatch: %+v ok=%v", route, ok)
	}

	// Just before the 180 s timeout nothing happens.
	clock.Advance(179 * time.Second)
	if events := engine.Tick(); len(events) != 0 {
		t.Fatalf("events before timeout = %v, want none", events)
	}
	if route, _ := engine.Lookup(prefix); route.State != StateReachable {
		t.Fatalf("route invalidated too early: %+v", route)
	}

	// At 180 s the route becomes unreachable and enters garbage collection.
	clock.Advance(1 * time.Second)
	events := engine.Tick()
	if len(events) != 1 || events[0].Type != EventTimeout || events[0].Prefix != prefix {
		t.Fatalf("timeout events = %v", events)
	}
	route, ok = engine.Lookup(prefix)
	if !ok || route.State != StateInvalid || route.Metric != Infinity || route.TimeoutAt != (time.Time{}) {
		t.Fatalf("invalidated route mismatch: %+v ok=%v", route, ok)
	}
	if !route.GCAt.Equal(clock.Now().Add(120 * time.Second)) {
		t.Fatalf("GCAt = %v, want %v", route.GCAt, clock.Now().Add(120*time.Second))
	}

	// The invalid route must still be advertised as 16 (no black-hole
	// silence) and survive just before the GC deadline.
	clock.Advance(119 * time.Second)
	if events := engine.Tick(); len(events) != 0 {
		t.Fatalf("unexpected events before GC: %v", events)
	}
	if _, ok := engine.Lookup(prefix); !ok {
		t.Fatal("route disappeared before garbage-collection deadline")
	}

	// At 120 s into garbage collection the entry is physically deleted.
	clock.Advance(1 * time.Second)
	events = engine.Tick()
	if len(events) != 1 || events[0].Type != EventGarbageCollected || events[0].Prefix != prefix {
		t.Fatalf("GC events = %v", events)
	}
	if _, ok := engine.Lookup(prefix); ok {
		t.Fatal("ghost route survived garbage collection")
	}
}

func TestRefreshResetsTimeoutAndResurrects(t *testing.T) {
	engine, clock := newTestEngine(t, 2)
	prefix := mustPrefix(t, "2001:db8:beef::/64")

	if _, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, 3))); err != nil {
		t.Fatalf("handle: %v", err)
	}

	// Refresh 100 s in: the timeout deadline moves forward.
	clock.Advance(100 * time.Second)
	engine.Tick()
	if _, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, 3))); err != nil {
		t.Fatalf("refresh: %v", err)
	}
	clock.Advance(179 * time.Second)
	if events := engine.Tick(); len(events) != 0 {
		t.Fatalf("refreshed route timed out too soon: %v", events)
	}
	clock.Advance(1 * time.Second)
	engine.Tick()
	if r, _ := engine.Lookup(prefix); r.State != StateInvalid {
		t.Fatalf("expected invalid route, got %+v", r)
	}

	// A reachable re-announcement from the same gateway resurrects it.
	clock.Advance(60 * time.Second)
	changed, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, 2)))
	if err != nil {
		t.Fatalf("resurrect: %v", err)
	}
	if len(changed) != 1 {
		t.Fatalf("resurrection change not reported: %v", changed)
	}
	r, ok := engine.Lookup(prefix)
	if !ok || r.State != StateReachable || r.Metric != 3 || r.GCAt != (time.Time{}) {
		t.Fatalf("resurrected route mismatch: %+v ok=%v", r, ok)
	}
}

func TestSourceAddressValidation(t *testing.T) {
	engine, _ := newTestEngine(t, 3)
	prefix := mustPrefix(t, "2001:db8:5c::/64")
	wire := responseWire(t, RouteRTE(prefix, 0, 1))

	if _, err := engine.HandleResponse("eth0", mustAddr(t, "2001:db8::1"), wire); err != ErrInvalidSource {
		t.Fatalf("global source err = %v, want ErrInvalidSource", err)
	}
	// Self-originated update is rejected.
	if _, err := engine.HandleResponse("eth0", ll(100), wire); err != ErrOwnAddress {
		t.Fatalf("own source err = %v, want ErrOwnAddress", err)
	}
	// Unknown interface.
	if _, err := engine.HandleResponse("nope", ll(1), wire); err != ErrUnknownInterface {
		t.Fatalf("unknown iface err = %v, want ErrUnknownInterface", err)
	}
	// No ghost route should ever have been created.
	if _, ok := engine.Lookup(prefix); ok {
		t.Fatal("invalid update created a ghost route")
	}
}

func TestUnreachableNeverInstallsGhostRoute(t *testing.T) {
	engine, _ := newTestEngine(t, 4)
	prefix := mustPrefix(t, "2001:db8:60::/64")

	changed, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, Infinity)))
	if err != nil {
		t.Fatalf("handle metric-16: %v", err)
	}
	if len(changed) != 0 {
		t.Fatalf("metric-16 for unknown prefix reported changes: %v", changed)
	}
	if _, ok := engine.Lookup(prefix); ok {
		t.Fatal("metric-16 announcement installed a ghost route")
	}

	// A 15-hop advertisement becomes 16 after the local hop: unreachable,
	// so it must not be installed either.
	if _, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, 15))); err != nil {
		t.Fatalf("handle 15-hop: %v", err)
	}
	if _, ok := engine.Lookup(prefix); ok {
		t.Fatal("16-hop saturated route must not be installed")
	}

	// A reachable advertisement installs normally with the hop increment.
	if _, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, 14))); err != nil {
		t.Fatalf("handle 14-hop: %v", err)
	}
	r, ok := engine.Lookup(prefix)
	if !ok || r.Metric != 15 || r.State != StateReachable {
		t.Fatalf("reachable route mismatch: %+v ok=%v", r, ok)
	}
	if addMetric(15) != Infinity || addMetric(16) != Infinity || !IsUnreachable(addMetric(15)) {
		t.Fatal("metric saturation at infinity is wrong")
	}
}

func TestBetterGatewayOnlyReplacesStrictlyLowerMetric(t *testing.T) {
	engine, _ := newTestEngine(t, 5)
	prefix := mustPrefix(t, "2001:db8:70::/64")

	if _, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, 4))); err != nil {
		t.Fatal(err)
	}
	// Equal cost alternative: ignored.
	if changed, err := engine.HandleResponse("eth0", ll(2),
		responseWire(t, RouteRTE(prefix, 0, 4))); err != nil || len(changed) != 0 {
		t.Fatalf("equal-cost handling: changed=%v err=%v", changed, err)
	}
	r, _ := engine.Lookup(prefix)
	if r.NextHop != ll(1) {
		t.Fatalf("equal-cost alternative replaced the route: %+v", r)
	}
	// Strictly better gateway wins.
	if _, err := engine.HandleResponse("eth0", ll(2),
		responseWire(t, RouteRTE(prefix, 0, 2))); err != nil {
		t.Fatal(err)
	}
	r, _ = engine.Lookup(prefix)
	if r.NextHop != ll(2) || r.Metric != 3 {
		t.Fatalf("better gateway not installed: %+v", r)
	}
	// Metric-16 from a non-selected gateway must not tear down the route.
	if changed, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, Infinity))); err != nil || len(changed) != 0 {
		t.Fatalf("foreign metric-16 handling: changed=%v err=%v", changed, err)
	}
	if r, _ := engine.Lookup(prefix); r.State != StateReachable {
		t.Fatalf("foreign metric-16 removed active route: %+v", r)
	}
}
