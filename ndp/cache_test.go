package ndp

import (
	"errors"
	"net"
	"net/netip"
	"reflect"
	"sync"
	"testing"
	"time"
)

var (
	testEpoch = time.Date(2026, time.December, 5, 0, 0, 0, 0, time.UTC)
	testMAC1  = net.HardwareAddr{0x02, 0x00, 0x00, 0x00, 0x00, 0x01}
	testMAC2  = net.HardwareAddr{0x02, 0x00, 0x00, 0x00, 0x00, 0x02}
)

type sendRecord struct {
	target net.IP
	link   net.HardwareAddr
	packet []byte
}

type recorder struct {
	mu sync.Mutex

	solicitations []NeighborSolicitation
	sent          []sendRecord
	unreachable   [][]byte
	neighborDown  []net.IP
	routersDown   []net.IP
	sendErr       error
}

func (r *recorder) config(clock Clock, mutate func(*Config)) Config {
	cfg := Config{
		Clock:            clock,
		SendSolicitation: r.recordSolicitation,
		SendData:         r.recordSend,
		OnDestinationUnreachable: func(target net.IP, packet []byte) {
			r.mu.Lock()
			r.unreachable = append(r.unreachable, cloneBytes(packet))
			r.mu.Unlock()
		},
		OnNeighborUnreachable: func(target net.IP) {
			r.mu.Lock()
			r.neighborDown = append(r.neighborDown, cloneIP(target))
			r.mu.Unlock()
		},
		OnRouterRemoved: func(target net.IP) {
			r.mu.Lock()
			r.routersDown = append(r.routersDown, cloneIP(target))
			r.mu.Unlock()
		},
	}
	if mutate != nil {
		mutate(&cfg)
	}
	return cfg
}

func (r *recorder) recordSolicitation(ns NeighborSolicitation) {
	r.mu.Lock()
	ns.Target = cloneIP(ns.Target)
	ns.Destination = cloneIP(ns.Destination)
	ns.SourceLinkLayerAddress = cloneMAC(ns.SourceLinkLayerAddress)
	r.solicitations = append(r.solicitations, ns)
	r.mu.Unlock()
}

func (r *recorder) recordSend(target net.IP, link net.HardwareAddr, packet []byte) error {
	r.mu.Lock()
	r.sent = append(r.sent, sendRecord{
		target: cloneIP(target),
		link:   cloneMAC(link),
		packet: cloneBytes(packet),
	})
	err := r.sendErr
	r.mu.Unlock()
	return err
}

func (r *recorder) sentPackets() [][]byte {
	r.mu.Lock()
	defer r.mu.Unlock()
	result := make([][]byte, len(r.sent))
	for i := range r.sent {
		result[i] = cloneBytes(r.sent[i].packet)
	}
	return result
}

func (r *recorder) solicitationsSnapshot() []NeighborSolicitation {
	r.mu.Lock()
	defer r.mu.Unlock()
	result := make([]NeighborSolicitation, len(r.solicitations))
	copy(result, r.solicitations)
	return result
}

func (r *recorder) reset() {
	r.mu.Lock()
	r.solicitations = nil
	r.sent = nil
	r.unreachable = nil
	r.neighborDown = nil
	r.routersDown = nil
	r.mu.Unlock()
}

func seedReachable(t *testing.T, cache *NeighborCache, rec *recorder, target net.IP, router bool) {
	t.Helper()
	if err := cache.Send(target, []byte("__seed")); err != nil {
		t.Fatalf("seed Send: %v", err)
	}
	if err := cache.ReceiveNA(NA{
		Target:                 target,
		Router:                 router,
		Solicited:              true,
		Override:               true,
		TargetLinkLayerAddress: testMAC1,
	}); err != nil {
		t.Fatalf("seed ReceiveNA: %v", err)
	}
	rec.reset()
}

func mustIP(t *testing.T, value string) net.IP {
	t.Helper()
	ip := net.ParseIP(value)
	if ip == nil || ip.To4() != nil {
		t.Fatalf("invalid IPv6 test address %q", value)
	}
	return ip
}

func TestSolicitedNodeMulticast(t *testing.T) {
	cases := []struct {
		input string
		want  string
	}{
		{"2001:db8::1", "ff02::1:ff00:1"},
		{"fe80::1234:5678", "ff02::1:ff34:5678"},
		{"2001:db8:aaaa:bbbb:cccc:dddd:eeee:ffff", "ff02::1:ffee:ffff"},
	}
	for _, tc := range cases {
		t.Run(tc.input, func(t *testing.T) {
			got := SolicitedNodeMulticast(mustIP(t, tc.input))
			want := mustIP(t, tc.want)
			if !reflect.DeepEqual(got, want) {
				t.Fatalf("SolicitedNodeMulticast(%s) = %v, want %v", tc.input, got, want)
			}

			addr := netip.MustParseAddr(tc.input)
			if got := SolicitedNodeMulticastAddr(addr); got != netip.MustParseAddr(tc.want) {
				t.Fatalf("SolicitedNodeMulticastAddr(%s) = %v, want %v", tc.input, got, tc.want)
			}
		})
	}

	for _, input := range []net.IP{nil, net.ParseIP("192.0.2.1"), net.IPv6unspecified, net.ParseIP("ff02::1")} {
		if got := SolicitedNodeMulticast(input); got != nil {
			t.Fatalf("SolicitedNodeMulticast(%v) = %v, want nil", input, got)
		}
	}
}

func TestIncompleteQueueBoundedAndFlushed(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, func(cfg *Config) {
		cfg.MaxPendingPackets = 2
	}))
	target := mustIP(t, "2001:db8::1")

	if err := cache.Send(target, []byte("oldest")); err != nil {
		t.Fatalf("Send oldest: %v", err)
	}
	if err := cache.Send(target, []byte("second")); err != nil {
		t.Fatalf("Send second: %v", err)
	}
	if err := cache.Send(target, []byte("third")); err != nil {
		t.Fatalf("Send third: %v", err)
	}

	info, ok := cache.Lookup(target)
	if !ok {
		t.Fatal("entry was not created")
	}
	if info.State != INCOMPLETE {
		t.Fatalf("state = %v, want INCOMPLETE", info.State)
	}
	if info.PendingPackets != 2 || info.DroppedPackets != 1 {
		t.Fatalf("pending/dropped = %d/%d, want 2/1", info.PendingPackets, info.DroppedPackets)
	}

	ns := rec.solicitationsSnapshot()
	if len(ns) != 1 {
		t.Fatalf("solicitations = %d, want 1", len(ns))
	}
	if want := mustIP(t, "ff02::1:ff00:1"); !reflect.DeepEqual(ns[0].Destination, want) {
		t.Fatalf("NS destination = %v, want %v", ns[0].Destination, want)
	}
	if ns[0].Attempt != 1 || ns[0].Unicast {
		t.Fatalf("first NS = %+v, want attempt 1 multicast", ns[0])
	}

	if err := cache.ReceiveNA(NA{
		Target:                 target,
		Solicited:              true,
		Override:               true,
		TargetLinkLayerAddress: testMAC1,
	}); err != nil {
		t.Fatalf("ReceiveNA: %v", err)
	}

	info, ok = cache.Lookup(target)
	if !ok || info.State != REACHABLE {
		t.Fatalf("resolved state = %v, exists=%v, want REACHABLE", info.State, ok)
	}
	if info.PendingPackets != 0 {
		t.Fatalf("pending = %d, want 0", info.PendingPackets)
	}
	if !reflect.DeepEqual(info.LinkLayerAddress, testMAC1) {
		t.Fatalf("link address = %v, want %v", info.LinkLayerAddress, testMAC1)
	}
	if got := rec.sentPackets(); !reflect.DeepEqual(got, [][]byte{[]byte("second"), []byte("third")}) {
		t.Fatalf("flushed packets = %q, want second,third", got)
	}
}

func TestIncompleteRetriesTimeoutAndICMPv6Report(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, func(cfg *Config) {
		cfg.RetransTimer = time.Second
		cfg.MaxMulticastSolicit = 3
	}))
	target := mustIP(t, "fe80::1234:5678")
	payloads := [][]byte{[]byte("lost-1"), []byte("lost-2")}

	for _, payload := range payloads {
		if err := cache.Send(target, payload); err != nil {
			t.Fatalf("Send: %v", err)
		}
	}
	if state, _ := cache.State(target); state != INCOMPLETE {
		t.Fatalf("state = %v, want INCOMPLETE", state)
	}

	// The first NS is sent on entry creation.
	clock.Advance(time.Second)
	cache.Tick()
	clock.Advance(time.Second)
	cache.Tick()
	if _, ok := cache.Lookup(target); !ok {
		t.Fatal("entry disappeared before the final retransmission timer")
	}
	ns := rec.solicitationsSnapshot()
	if len(ns) != 3 {
		t.Fatalf("solicitations = %d, want 3", len(ns))
	}
	for i, got := range ns {
		if got.Attempt != i+1 {
			t.Fatalf("solicitation %d attempt = %d, want %d", i, got.Attempt, i+1)
		}
		if got.Unicast {
			t.Fatalf("solicitation %d unexpectedly unicast", i)
		}
	}

	clock.Advance(time.Second)
	cache.Tick()
	if _, ok := cache.Lookup(target); ok {
		t.Fatal("entry still exists after all multicast solicitations timed out")
	}
	if got := rec.sentPackets(); len(got) != 0 {
		t.Fatalf("data sent unexpectedly: %q", got)
	}

	rec.mu.Lock()
	unreachable := append([][]byte(nil), rec.unreachable...)
	rec.mu.Unlock()
	if len(unreachable) != 2 ||
		string(unreachable[0]) != string(payloads[0]) ||
		string(unreachable[1]) != string(payloads[1]) {
		t.Fatalf("unreachable reports = %q, want %q", unreachable, payloads)
	}
}

func TestNeighborAdvertisementFlagTruthTable(t *testing.T) {
	target := mustIP(t, "2001:db8::abcd")

	for mask := 0; mask < 8; mask++ {
		mask := mask
		t.Run(flagMaskName(mask), func(t *testing.T) {
			clock := NewManualClock(testEpoch)
			rec := &recorder{}
			cache := New(rec.config(clock, nil))

			router := mask&4 != 0
			solicited := mask&2 != 0
			override := mask&1 != 0

			// Establish a REACHABLE entry whose existing address is MAC1.
			seedReachable(t, cache, rec, target, true)

			wantState := REACHABLE
			wantMAC := testMAC2
			if !override {
				wantMAC = testMAC1
				wantState = STALE
			} else if !solicited {
				wantState = STALE
			}

			if err := cache.ReceiveNA(NA{
				Target:                 target,
				Router:                 router,
				Solicited:              solicited,
				Override:               override,
				TargetLinkLayerAddress: testMAC2,
			}); err != nil {
				t.Fatalf("table ReceiveNA: %v", err)
			}

			info, ok := cache.Lookup(target)
			if !ok {
				t.Fatal("entry disappeared")
			}
			if info.State != wantState {
				t.Fatalf("state = %v, want %v", info.State, wantState)
			}
			if !reflect.DeepEqual(info.LinkLayerAddress, wantMAC) {
				t.Fatalf("MAC = %v, want %v", info.LinkLayerAddress, wantMAC)
			}
			if info.IsRouter != router {
				t.Fatalf("IsRouter = %v, want %v", info.IsRouter, router)
			}
			if router {
				if !cache.IsDefaultRouter(target) {
					t.Fatal("router missing from default router list")
				}
			} else {
				if cache.IsDefaultRouter(target) {
					t.Fatal("non-router remained in default router list")
				}
				rec.mu.Lock()
				removed := len(rec.routersDown)
				rec.mu.Unlock()
				if removed != 1 {
					t.Fatalf("router removal callbacks = %d, want 1", removed)
				}
			}
		})
	}
}

func TestIncompleteAdvertisementFlagTruthTable(t *testing.T) {
	target := mustIP(t, "2001:db8::ac")

	for mask := 0; mask < 8; mask++ {
		mask := mask
		t.Run(flagMaskName(mask), func(t *testing.T) {
			clock := NewManualClock(testEpoch)
			rec := &recorder{}
			cache := New(rec.config(clock, nil))
			if err := cache.Send(target, []byte("queued")); err != nil {
				t.Fatalf("Send: %v", err)
			}

			router := mask&4 != 0
			solicited := mask&2 != 0
			override := mask&1 != 0
			if err := cache.ReceiveNA(NA{
				Target:                 target,
				Router:                 router,
				Solicited:              solicited,
				Override:               override,
				TargetLinkLayerAddress: testMAC1,
			}); err != nil {
				t.Fatalf("ReceiveNA: %v", err)
			}

			info, ok := cache.Lookup(target)
			if !ok {
				t.Fatal("entry disappeared")
			}
			wantState := STALE
			if solicited {
				wantState = REACHABLE
			}
			if info.State != wantState {
				t.Fatalf("state = %v, want %v", info.State, wantState)
			}
			if !reflect.DeepEqual(info.LinkLayerAddress, testMAC1) {
				t.Fatalf("MAC = %v, want %v", info.LinkLayerAddress, testMAC1)
			}
			if info.PendingPackets != 0 {
				t.Fatalf("pending = %d, want 0", info.PendingPackets)
			}
			if got := rec.sentPackets(); len(got) != 1 || string(got[0]) != "queued" {
				t.Fatalf("flushed packets = %q", got)
			}
			if info.IsRouter != router || cache.IsDefaultRouter(target) != router {
				t.Fatalf("router flag/list = %v/%v, want %v", info.IsRouter, cache.IsDefaultRouter(target), router)
			}
		})
	}
}

func TestUnknownNeighborAdvertisementIsIgnored(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, nil))
	target := mustIP(t, "2001:db8::aa")

	if err := cache.ReceiveNA(NA{
		Target:                 target,
		Router:                 true,
		Solicited:              true,
		Override:               true,
		TargetLinkLayerAddress: testMAC1,
	}); err != nil {
		t.Fatalf("ReceiveNA: %v", err)
	}
	if _, ok := cache.Lookup(target); ok {
		t.Fatal("NA for an unknown target created a cache entry")
	}
	if cache.IsDefaultRouter(target) {
		t.Fatal("NA for an unknown target created a default router")
	}
}

func TestResolvedSameAddressStateRules(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, nil))
	target := mustIP(t, "2001:db8::ab")

	seedReachable(t, cache, rec, target, false)
	if err := cache.ReceiveNA(NA{
		Target:                 target,
		Override:               false,
		TargetLinkLayerAddress: testMAC1,
	}); err != nil {
		t.Fatalf("ReceiveNA: %v", err)
	}
	if state, _ := cache.State(target); state != REACHABLE {
		t.Fatalf("non-Override NA for same address changed state to %v, want REACHABLE", state)
	}

	if err := cache.ReceiveNA(NA{
		Target:                 target,
		Override:               true,
		TargetLinkLayerAddress: testMAC1,
	}); err != nil {
		t.Fatalf("overriding ReceiveNA: %v", err)
	}
	if state, _ := cache.State(target); state != STALE {
		t.Fatalf("O=1/S=0 NA for same address state = %v, want STALE", state)
	}

	if err := cache.ReceiveNA(NA{
		Target:                 target,
		Override:               true,
		Solicited:              true,
		TargetLinkLayerAddress: testMAC1,
	}); err != nil {
		t.Fatalf("solicited overriding ReceiveNA: %v", err)
	}
	if state, _ := cache.State(target); state != REACHABLE {
		t.Fatalf("O=1/S=1 NA state = %v, want REACHABLE", state)
	}
}

func flagMaskName(mask int) string {
	parts := []string{}
	if mask&4 != 0 {
		parts = append(parts, "R")
	}
	if mask&2 != 0 {
		parts = append(parts, "S")
	}
	if mask&1 != 0 {
		parts = append(parts, "O")
	}
	if len(parts) == 0 {
		return "none"
	}
	result := ""
	for _, part := range parts {
		result += part
	}
	return result
}

func TestIncompleteAdvertisementWithoutSolicitedBecomesStale(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, nil))
	target := mustIP(t, "2001:db8::10")
	if err := cache.Send(target, []byte("queued")); err != nil {
		t.Fatalf("Send: %v", err)
	}

	if err := cache.ReceiveNA(NA{
		Target:                 target,
		TargetLinkLayerAddress: testMAC1,
	}); err != nil {
		t.Fatalf("ReceiveNA: %v", err)
	}
	info, ok := cache.Lookup(target)
	if !ok || info.State != STALE {
		t.Fatalf("state = %v, exists=%v, want STALE", info.State, ok)
	}
	if !reflect.DeepEqual(info.LinkLayerAddress, testMAC1) {
		t.Fatalf("link address = %v, want %v", info.LinkLayerAddress, testMAC1)
	}
	if info.PendingPackets != 0 {
		t.Fatalf("pending = %d, want 0", info.PendingPackets)
	}
	if got := rec.sentPackets(); len(got) != 1 || string(got[0]) != "queued" {
		t.Fatalf("S=0 NA flushed packets = %q, want queued", got)
	}
}

func TestIncompleteAdvertisementWithoutTLLAIsDiscarded(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, nil))
	target := mustIP(t, "2001:db8::11")
	if err := cache.Send(target, []byte("queued")); err != nil {
		t.Fatalf("Send: %v", err)
	}

	if err := cache.ReceiveNA(NA{
		Target:    target,
		Solicited: true,
	}); err != nil {
		t.Fatalf("ReceiveNA: %v", err)
	}
	info, ok := cache.Lookup(target)
	if !ok || info.State != INCOMPLETE {
		t.Fatalf("state = %v, exists=%v, want INCOMPLETE", info.State, ok)
	}
	if info.PendingPackets != 1 {
		t.Fatalf("pending = %d, want 1", info.PendingPackets)
	}
	if info.LinkLayerAddress != nil {
		t.Fatalf("link address = %v, want nil", info.LinkLayerAddress)
	}
}

func TestNUDStaleDelayProbeAndTimeout(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, func(cfg *Config) {
		cfg.ReachableTime = 10 * time.Second
		cfg.RetransTimer = time.Second
		cfg.DelayFirstProbeTime = 5 * time.Second
		cfg.MaxUnicastSolicit = 3
	}))
	target := mustIP(t, "2001:db8::20")

	seedReachable(t, cache, rec, target, false)
	clock.Advance(10 * time.Second)
	cache.Tick()
	state, _ := cache.State(target)
	if state != STALE {
		t.Fatalf("expired REACHABLE state = %v, want STALE", state)
	}

	if err := cache.Send(target, []byte("nud")); err != nil {
		t.Fatalf("Send: %v", err)
	}
	if got := rec.sentPackets(); len(got) != 1 || string(got[0]) != "nud" {
		t.Fatalf("STALE send = %q, want immediate nud", got)
	}
	state, _ = cache.State(target)
	if state != DELAY {
		t.Fatalf("state after STALE send = %v, want DELAY", state)
	}

	clock.Advance(5*time.Second - time.Nanosecond)
	cache.Tick()
	if state, _ := cache.State(target); state != DELAY {
		t.Fatalf("state before DELAY_FIRST_PROBE_TIME = %v, want DELAY", state)
	}
	if len(rec.solicitationsSnapshot()) != 0 {
		t.Fatal("unicast NS sent before DELAY_FIRST_PROBE_TIME")
	}

	clock.Advance(time.Nanosecond)
	cache.Tick()
	state, _ = cache.State(target)
	if state != PROBE {
		t.Fatalf("state at DELAY_FIRST_PROBE_TIME = %v, want PROBE", state)
	}
	ns := rec.solicitationsSnapshot()
	if len(ns) != 1 {
		t.Fatalf("probe count = %d, want 1", len(ns))
	}
	if !ns[0].Unicast || !reflect.DeepEqual(ns[0].Destination, target) {
		t.Fatalf("first probe = %+v, want unicast to target", ns[0])
	}

	clock.Advance(time.Second)
	cache.Tick()
	clock.Advance(time.Second)
	cache.Tick()
	ns = rec.solicitationsSnapshot()
	if len(ns) != 3 {
		t.Fatalf("probe count = %d, want 3", len(ns))
	}
	for i, got := range ns {
		if got.Attempt != i+1 {
			t.Fatalf("probe %d attempt = %d, want %d", i, got.Attempt, i+1)
		}
		if !got.Unicast {
			t.Fatalf("probe %d was multicast", i)
		}
	}

	clock.Advance(time.Second)
	cache.Tick()
	if _, ok := cache.Lookup(target); ok {
		t.Fatal("neighbor survived MAX_UNICAST_SOLICIT probes")
	}
	rec.mu.Lock()
	down := append([]net.IP(nil), rec.neighborDown...)
	rec.mu.Unlock()
	if len(down) != 1 || !reflect.DeepEqual(down[0], target) {
		t.Fatalf("neighbor unreachable callbacks = %v, want [%v]", down, target)
	}
}

func TestProbeKeepsOldMACWhenOverrideIsClear(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, func(cfg *Config) {
		cfg.ReachableTime = 10 * time.Second
		cfg.RetransTimer = time.Second
		cfg.DelayFirstProbeTime = 5 * time.Second
	}))
	target := mustIP(t, "2001:db8::21")
	seedReachable(t, cache, rec, target, false)

	clock.Advance(10 * time.Second)
	cache.Tick()
	if err := cache.Send(target, []byte("probe")); err != nil {
		t.Fatalf("Send: %v", err)
	}
	clock.Advance(5 * time.Second)
	cache.Tick()
	if state, _ := cache.State(target); state != PROBE {
		t.Fatalf("state = %v, want PROBE", state)
	}

	if err := cache.ReceiveNA(NA{
		Target:                 target,
		Override:               false,
		TargetLinkLayerAddress: testMAC2,
	}); err != nil {
		t.Fatalf("ReceiveNA: %v", err)
	}
	info, ok := cache.Lookup(target)
	if !ok || info.State != PROBE {
		t.Fatalf("state = %v, exists=%v, want PROBE", info.State, ok)
	}
	if !reflect.DeepEqual(info.LinkLayerAddress, testMAC1) {
		t.Fatalf("MAC = %v, want unchanged %v", info.LinkLayerAddress, testMAC1)
	}

	if err := cache.ReceiveNA(NA{
		Target:                 target,
		Solicited:              true,
		Override:               true,
		TargetLinkLayerAddress: testMAC2,
	}); err != nil {
		t.Fatalf("overriding ReceiveNA: %v", err)
	}
	info, _ = cache.Lookup(target)
	if info.State != REACHABLE || !reflect.DeepEqual(info.LinkLayerAddress, testMAC2) {
		t.Fatalf("override result = %v/%v, want REACHABLE/%v", info.State, info.LinkLayerAddress, testMAC2)
	}
}

func TestReachabilityConfirmationStopsDelayProbe(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, func(cfg *Config) {
		cfg.DelayFirstProbeTime = 5 * time.Second
		cfg.RetransTimer = time.Second
	}))
	target := mustIP(t, "2001:db8::30")

	seedReachable(t, cache, rec, target, false)
	clock.Advance(DefaultReachableTime)
	cache.Tick()
	if err := cache.Send(target, []byte("data")); err != nil {
		t.Fatalf("Send: %v", err)
	}
	clock.Advance(3 * time.Second)
	if !cache.ReachabilityConfirmed(target) {
		t.Fatal("ReachabilityConfirmed returned false")
	}
	if state, _ := cache.State(target); state != REACHABLE {
		t.Fatalf("state after confirmation = %v, want REACHABLE", state)
	}
	clock.Advance(2 * time.Second)
	cache.Tick()
	if len(rec.solicitationsSnapshot()) != 0 {
		t.Fatal("probe sent after upper-layer reachability confirmation")
	}
}

func TestUnsolicitedNSUpdatesStaleAndRouterRemoval(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, nil))
	router := mustIP(t, "2001:db8::40")
	other := mustIP(t, "2001:db8::41")

	seedReachable(t, cache, rec, router, true)
	if !cache.IsDefaultRouter(router) {
		t.Fatal("router was not added to the default-router list")
	}

	if err := cache.ReceiveNS(NS{
		Target:                 other,
		Source:                 router,
		SourceLinkLayerAddress: testMAC2,
	}); err != nil {
		t.Fatalf("ReceiveNS: %v", err)
	}
	info, ok := cache.Lookup(router)
	if !ok || info.State != STALE {
		t.Fatalf("NS learned state = %v, exists=%v, want STALE", info.State, ok)
	}
	if !reflect.DeepEqual(info.LinkLayerAddress, testMAC2) {
		t.Fatalf("NS learned MAC = %v, want %v", info.LinkLayerAddress, testMAC2)
	}
	if !cache.IsDefaultRouter(router) {
		t.Fatal("NS incorrectly cleared router status")
	}

	if err := cache.ReceiveNA(NA{
		Target:                 router,
		Router:                 false,
		Solicited:              true,
		Override:               true,
		TargetLinkLayerAddress: testMAC2,
	}); err != nil {
		t.Fatalf("clearing ReceiveNA: %v", err)
	}
	if cache.IsDefaultRouter(router) {
		t.Fatal("router remained after Router flag changed true -> false")
	}
	rec.mu.Lock()
	removed := append([]net.IP(nil), rec.routersDown...)
	rec.mu.Unlock()
	if len(removed) != 1 || !reflect.DeepEqual(removed[0], router) {
		t.Fatalf("router removal callbacks = %v, want [%v]", removed, router)
	}

	if err := cache.ReceiveNS(NS{
		Target:                 other,
		Source:                 net.IPv6unspecified,
		SourceLinkLayerAddress: testMAC1,
	}); err != nil {
		t.Fatalf("DAD ReceiveNS: %v", err)
	}
	if _, ok := cache.Lookup(other); ok {
		t.Fatal("DAD NS from :: created a cache entry")
	}
}

func TestSendDataErrorIsReturned(t *testing.T) {
	clock := NewManualClock(testEpoch)
	rec := &recorder{}
	cache := New(rec.config(clock, nil))
	target := mustIP(t, "2001:db8::50")
	seedReachable(t, cache, rec, target, false)
	wantErr := errors.New("link down")
	rec.mu.Lock()
	rec.sendErr = wantErr
	rec.mu.Unlock()
	if err := cache.Send(target, []byte("x")); err != nil {
		if !errors.Is(err, wantErr) {
			t.Fatalf("Send error = %v, want %v", err, wantErr)
		}
	} else {
		t.Fatal("Send returned nil despite data-plane error")
	}
}
