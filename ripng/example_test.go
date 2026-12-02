package ripng_test

import (
	"fmt"
	"net/netip"
	"time"

	"prescreen.local/ps-808f8b8d80/ripng"
)

func Example() {
	// A shared virtual clock drives every timer deterministically.
	clock := ripng.NewVirtualClock()
	engine, err := ripng.NewEngine(clock, 1, ripng.DefaultTimers())
	if err != nil {
		panic(err)
	}
	if err := engine.AddInterface(ripng.InterfaceConfig{
		Name:          "eth0",
		LinkLocal:     netip.MustParseAddr("fe80::100"),
		SplitHorizon:  true,
		PoisonReverse: true,
	}); err != nil {
		panic(err)
	}

	// Decode an inbound response that uses a Next-Hop RTE.
	prefix := netip.MustParsePrefix("2001:db8::/64")
	wire, _ := (&ripng.Message{
		Command: ripng.CommandResponse,
		Entries: []ripng.Entry{
			ripng.NextHopRTE(netip.MustParseAddr("fe80::1")),
			ripng.RouteRTE(prefix, 0, 4),
		},
	}).Marshal()

	if _, err := engine.HandleResponse("eth0", netip.MustParseAddr("fe80::1"), wire); err != nil {
		panic(err)
	}
	route, ok := engine.Lookup(prefix)
	fmt.Printf("installed: ok=%v metric=%d next-hop=%s\n", ok, route.Metric, route.NextHop)

	// Advance past the 180 s timeout: the route becomes unreachable (16).
	clock.Advance(180 * time.Second)
	for _, ev := range engine.Tick() {
		fmt.Printf("event: %d prefix=%s\n", ev.Type, ev.Prefix)
	}
	route, _ = engine.Lookup(prefix)
	fmt.Printf("after timeout: state=%d metric=%d\n", route.State, route.Metric)

	// Advance the remaining 120 s: garbage collection deletes the entry.
	clock.Advance(120 * time.Second)
	engine.Tick()
	_, ok = engine.Lookup(prefix)
	fmt.Printf("after GC: present=%v\n", ok)

	// Output:
	// installed: ok=true metric=5 next-hop=fe80::1
	// event: 0 prefix=2001:db8::/64
	// after timeout: state=1 metric=16
	// after GC: present=false
}
