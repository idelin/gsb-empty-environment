package ripng

import (
	"net/netip"
	"testing"
	"time"
)

func flatten(msgs []*Message) []Entry {
	var out []Entry
	for _, m := range msgs {
		out = append(out, m.Entries...)
	}
	return out
}

func findRoute(t *testing.T, entries []Entry, prefix netip.Prefix) (Entry, bool) {
	t.Helper()
	for _, e := range entries {
		if e.Kind == KindRoute && e.Prefix == prefix {
			return e, true
		}
	}
	return Entry{}, false
}

func TestSplitHorizonAndPoisonReverse(t *testing.T) {
	prefix := mustPrefix(t, "2001:db8:1a::/64")

	t.Run("plain split horizon", func(t *testing.T) {
		clock := NewVirtualClock()
		engine, err := NewEngine(clock, 7, DefaultTimers())
		if err != nil {
			t.Fatal(err)
		}
		if err := engine.AddInterface(InterfaceConfig{
			Name: "eth0", LinkLocal: ll(100), SplitHorizon: true,
		}); err != nil {
			t.Fatal(err)
		}
		if _, err := engine.HandleResponse("eth0", ll(1),
			responseWire(t, RouteRTE(prefix, 0, 3))); err != nil {
			t.Fatal(err)
		}
		msgs, err := engine.BuildFullResponse("eth0")
		if err != nil {
			t.Fatal(err)
		}
		if _, ok := findRoute(t, flatten(msgs), prefix); ok {
			t.Fatal("split horizon must suppress the learned prefix")
		}
	})

	t.Run("poison reverse", func(t *testing.T) {
		clock := NewVirtualClock()
		engine, err := NewEngine(clock, 8, DefaultTimers())
		if err != nil {
			t.Fatal(err)
		}
		if err := engine.AddInterface(InterfaceConfig{
			Name: "eth0", LinkLocal: ll(100), SplitHorizon: true, PoisonReverse: true,
		}); err != nil {
			t.Fatal(err)
		}
		if _, err := engine.HandleResponse("eth0", ll(1),
			responseWire(t, RouteRTE(prefix, 0, 3))); err != nil {
			t.Fatal(err)
		}
		msgs, err := engine.BuildFullResponse("eth0")
		if err != nil {
			t.Fatal(err)
		}
		e, ok := findRoute(t, flatten(msgs), prefix)
		if !ok {
			t.Fatal("poison reverse must still advertise the prefix")
		}
		if e.Metric != Infinity {
			t.Fatalf("poison reverse metric = %d, want 16", e.Metric)
		}
	})

	t.Run("connected routes always advertised", func(t *testing.T) {
		clock := NewVirtualClock()
		engine, _ := NewEngine(clock, 9, DefaultTimers())
		_ = engine.AddInterface(InterfaceConfig{
			Name: "eth0", LinkLocal: ll(100), SplitHorizon: true,
		})
		conn := mustPrefix(t, "2001:db8:1b::/64")
		if err := engine.AddConnectedRoute(conn, "eth0"); err != nil {
			t.Fatal(err)
		}
		msgs, err := engine.BuildFullResponse("eth0")
		if err != nil {
			t.Fatal(err)
		}
		e, ok := findRoute(t, flatten(msgs), conn)
		if !ok || e.Metric != 1 {
			t.Fatalf("connected route advertisement wrong: %+v ok=%v", e, ok)
		}
	})
}

func TestNextHopScopeSwitchOnAdvertisement(t *testing.T) {
	clock := NewVirtualClock()
	engine, _ := NewEngine(clock, 10, DefaultTimers())
	// eth0 and eth1 are different links.
	if err := engine.AddInterface(InterfaceConfig{
		Name: "eth0", LinkLocal: ll(100), SplitHorizon: true,
	}); err != nil {
		t.Fatal(err)
	}
	if err := engine.AddInterface(InterfaceConfig{
		Name: "eth1", LinkLocal: ll(200), SplitHorizon: true,
	}); err != nil {
		t.Fatal(err)
	}

	viaEth0 := mustPrefix(t, "2001:db8:2a::/64")
	viaEth1 := mustPrefix(t, "2001:db8:2b::/64")

	// Learn two prefixes on eth0, one with a named link-local next hop.
	msg := &Message{
		Command: CommandResponse,
		Entries: []Entry{
			NextHopRTE(ll(2)),
			RouteRTE(viaEth0, 0, 2),
			NextHopRTE(netip.IPv6Unspecified()),
			RouteRTE(viaEth1, 0, 4),
		},
	}
	wire, _ := msg.Marshal()
	if _, err := engine.HandleResponse("eth0", ll(1), wire); err != nil {
		t.Fatalf("learn: %v", err)
	}

	// Out of eth1 (another link): link-local next hops are not valid there,
	// so no Next-Hop RTE may be emitted and originator scope applies.
	msgs, err := engine.BuildFullResponse("eth1")
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range flatten(msgs) {
		if e.Kind == KindNextHop {
			t.Fatalf("link-local next hop leaked across interfaces: %+v", e)
		}
	}
	r0, ok := findRoute(t, flatten(msgs), viaEth0)
	if !ok || r0.Metric != 3 {
		t.Fatalf("viaEth0 on eth1 wrong: %+v ok=%v", r0, ok)
	}

	// Out of eth0 (same link): the named link-local next hop is valid and
	// must be emitted as a Next-Hop RTE before the route RTE.
	// Split horizon would suppress routes learned on the outgoing
	// interface, so use a disabled-split-horizon interface and a prefix
	// learned there to observe the same-link grouping.
	if err := engine.AddInterface(InterfaceConfig{
		Name: "eth2", LinkLocal: ll(99),
	}); err != nil {
		t.Fatal(err)
	}
	eth2Prefix := mustPrefix(t, "2001:db8:2c::/64")
	eth2Msg := &Message{
		Command: CommandResponse,
		Entries: []Entry{
			NextHopRTE(ll(2)),
			RouteRTE(eth2Prefix, 0, 2),
		},
	}
	eth2Wire, _ := eth2Msg.Marshal()
	if _, err := engine.HandleResponse("eth2", ll(1), eth2Wire); err != nil {
		t.Fatalf("learn on eth2: %v", err)
	}
	msgs, err = engine.BuildFullResponse("eth2")
	if err != nil {
		t.Fatal(err)
	}
	entries := flatten(msgs)
	sawNH := false
	for i, e := range entries {
		if e.Kind == KindNextHop && e.NextHop == ll(2) {
			sawNH = true
			if i+1 >= len(entries) || entries[i+1].Kind != KindRoute || entries[i+1].Prefix != eth2Prefix {
				t.Fatal("next-hop RTE not immediately scoped to viaEth0")
			}
		}
	}
	if !sawNH {
		t.Fatal("expected a Next-Hop RTE for the same-link link-local next hop")
	}
}

func TestTriggeredUpdateDebounceAndSuppression(t *testing.T) {
	clock := NewVirtualClock()
	timers := DefaultTimers()
	engine, err := NewEngine(clock, 11, timers)
	if err != nil {
		t.Fatal(err)
	}
	if err := engine.AddInterface(InterfaceConfig{
		Name: "eth0", LinkLocal: ll(100), SplitHorizon: true,
	}); err != nil {
		t.Fatal(err)
	}
	if err := engine.AddInterface(InterfaceConfig{
		Name: "eth1", LinkLocal: ll(200), SplitHorizon: true,
	}); err != nil {
		t.Fatal(err)
	}

	prefix := mustPrefix(t, "2001:db8:3a::/64")

	// Nothing due before any change.
	if due, _ := engine.DueTriggeredUpdates(); len(due) != 0 {
		t.Fatalf("unexpected triggered update: %v", due)
	}

	if _, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, 2))); err != nil {
		t.Fatal(err)
	}
	dueAt, ok := engine.PendingTriggeredAt("eth0")
	if !ok {
		t.Fatal("triggered update not scheduled after a route change")
	}
	minDue := clock.Now().Add(timers.TriggerMin)
	maxDue := clock.Now().Add(timers.TriggerMax)
	if dueAt.Before(minDue) || dueAt.After(maxDue) {
		t.Fatalf("due %v outside jitter window [%v,%v]", dueAt, minDue, maxDue)
	}

	// Not due before the jittered instant.
	clock.Advance(timers.TriggerMin - time.Second)
	if due, _ := engine.DueTriggeredUpdates(); len(due) != 0 {
		t.Fatal("triggered update fired too early")
	}

	// Coalescing: another change while pending must not push the deadline.
	firstDue := dueAt
	if _, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, 3))); err != nil {
		t.Fatal(err)
	}
	dueAt, _ = engine.PendingTriggeredAt("eth0")
	if !dueAt.Equal(firstDue) {
		t.Fatalf("deadline moved from %v to %v instead of coalescing", firstDue, dueAt)
	}

	// Suppression: send a full update, then the triggered update falls
	// inside the suppress window and must be dropped.
	clock.Advance(timers.TriggerMax)
	if _, err := engine.BuildFullResponse("eth0"); err != nil {
		t.Fatal(err)
	}
	// New change after the full update.
	if _, err := engine.HandleResponse("eth0", ll(1),
		responseWire(t, RouteRTE(prefix, 0, 4))); err != nil {
		t.Fatal(err)
	}
	clock.Advance(timers.TriggerMax)
	due, err := engine.DueTriggeredUpdates()
	if err != nil {
		t.Fatal(err)
	}
	for _, d := range due {
		if d.IfName == "eth0" {
			t.Fatalf("eth0 triggered update not suppressed: %v", d)
		}
	}

	// Outside the suppress window a triggered update carries only the
	// changed prefixes that are actually eligible on the interface.
	// The eth0-learned prefix is split-horizon suppressed on eth0, so use
	// a prefix learned on eth1 plus a connected prefix to observe two
	// advertised routes in the eth0 triggered update.
	other := mustPrefix(t, "2001:db8:3b::/64")
	if _, err := engine.HandleResponse("eth1", ll(2),
		responseWire(t, RouteRTE(other, 0, 5))); err != nil {
		t.Fatal(err)
	}
	conn := mustPrefix(t, "2001:db8:3c::/64")
	if err := engine.AddConnectedRoute(conn, "eth0"); err != nil {
		t.Fatal(err)
	}
	clock.Advance(timers.SuppressWindow + timers.TriggerMax)
	due, err = engine.DueTriggeredUpdates()
	if err != nil {
		t.Fatal(err)
	}
	// Both interfaces have pending changes; locate the eth0 update.
	var eth0Update *TriggeredUpdate
	for i := range due {
		if due[i].IfName == "eth0" {
			eth0Update = &due[i]
		}
	}
	if eth0Update == nil {
		t.Fatalf("missing eth0 triggered update in %+v", due)
	}
	entries := flatten(eth0Update.Messages)
	var routeCount int
	for _, e := range entries {
		if e.Kind == KindRoute {
			routeCount++
		}
	}
	if routeCount != 2 {
		t.Fatalf("triggered update carried %d routes, want 2 changed ones", routeCount)
	}
	if pending, ok := engine.PendingTriggeredAt("eth0"); ok {
		t.Fatalf("pending state not cleared after dispatch: %v", pending)
	}
}

func TestWholeTableRequest(t *testing.T) {
	clock := NewVirtualClock()
	engine, _ := NewEngine(clock, 12, DefaultTimers())
	_ = engine.AddInterface(InterfaceConfig{Name: "eth0", LinkLocal: ll(100), SplitHorizon: true})
	conn := mustPrefix(t, "2001:db8:4a::/64")
	if err := engine.AddConnectedRoute(conn, "eth0"); err != nil {
		t.Fatal(err)
	}

	req, _ := (&Message{
		Command: CommandRequest,
		Entries: []Entry{RouteRTE(mustPrefix(t, "::/0"), 0, Infinity)},
	}).Marshal()
	msgs, err := engine.HandleRequest("eth0", req)
	if err != nil {
		t.Fatalf("whole-table request: %v", err)
	}
	if _, ok := findRoute(t, flatten(msgs), conn); !ok {
		t.Fatal("response to whole-table request missing the connected prefix")
	}

	partial, _ := (&Message{
		Command: CommandRequest,
		Entries: []Entry{RouteRTE(mustPrefix(t, "2001:db8:4b::/64"), 0, Infinity)},
	}).Marshal()
	if _, err := engine.HandleRequest("eth0", partial); err != ErrPartialRequest {
		t.Fatalf("partial request err = %v, want ErrPartialRequest", err)
	}
}
