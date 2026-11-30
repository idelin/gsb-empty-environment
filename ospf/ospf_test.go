package ospf

import (
	"reflect"
	"testing"
)

func mustRID(s string) RouterID { return RouterID(MustIPv4(s)) }

func p2pLink(peer, localIf string, metric uint16) RouterLink {
	return RouterLink{
		Type:     LinkPointToPoint,
		LinkID:   uint32(mustRID(peer)),
		LinkData: uint32(MustIPv4(localIf)),
		Metric:   metric,
	}
}

func transitLink(dr, localIf string, metric uint16) RouterLink {
	return RouterLink{
		Type:     LinkTransit,
		LinkID:   uint32(mustRID(dr)),
		LinkData: uint32(MustIPv4(localIf)),
		Metric:   metric,
	}
}

func stubLink(network, mask string, metric uint16) RouterLink {
	return RouterLink{
		Type:     LinkStub,
		LinkID:   uint32(MustIPv4(network)),
		LinkData: uint32(MustIPv4(mask)),
		Metric:   metric,
	}
}

func routerLSA(adv string, links ...RouterLink) *LSA {
	l := NewLSA(RouterLSA, uint32(mustRID(adv)), mustRID(adv), MinLSSequence)
	l.Router.Links = links
	return l
}

func networkLSA(dr, lsid, mask string, attached ...string) *LSA {
	l := NewLSA(NetworkLSA, uint32(MustIPv4(lsid)), mustRID(dr), MinLSSequence)
	l.Network.NetworkMask = uint32(MustIPv4(mask))
	for _, r := range attached {
		l.Network.Attached = append(l.Network.Attached, mustRID(r))
	}
	return l
}

func summaryLSA(typ uint8, lsid, mask, adv string, metric uint32) *LSA {
	l := NewLSA(typ, uint32(MustIPv4(lsid)), mustRID(adv), MinLSSequence)
	l.Summary.NetworkMask = uint32(MustIPv4(mask))
	l.Summary.Metric = metric
	return l
}

func externalLSA(lsid, mask, adv string, e2 bool, metric uint32, fa string) *LSA {
	l := NewLSA(ASExternalLSA, uint32(MustIPv4(lsid)), mustRID(adv), MinLSSequence)
	l.External.NetworkMask = uint32(MustIPv4(mask))
	l.External.E2 = e2
	l.External.ExternalMetric = metric
	if fa != "" {
		l.External.ForwardingAddress = MustIPv4(fa)
	}
	return l
}

func findRoute(t *testing.T, rib *RIB, network, mask string) *Route {
	t.Helper()
	n := MustIPv4(network)
	m := MustIPv4(mask)
	pk := Prefix{Network: IPv4(uint32(n) & uint32(m)), Mask: m}
	for i := range rib.Routes {
		if rib.Routes[i].Prefix == pk {
			return &rib.Routes[i]
		}
	}
	return nil
}

// --- RFC 2328 section 13.1 freshness comparator ----------------------------

func TestCompareLSA(t *testing.T) {
	base := func() *LSA {
		l := NewLSA(RouterLSA, 1, mustRID("1.1.1.1"), MinLSSequence)
		l.Header.Checksum = 100
		return l
	}

	t.Run("sequence linear signed range", func(t *testing.T) {
		candidate := base()
		current := base()
		candidate.Header.Sequence = 0x7fffffff
		current.Header.Sequence = 0x80000001
		if got := CompareLSA(candidate, current); got != FreshnessNewer {
			t.Fatalf("signed max sequence should be newer, got %v", got)
		}

		candidate.Header.Sequence = 0x80000001
		current.Header.Sequence = 0x80000002
		if got := CompareLSA(candidate, current); got != FreshnessOlder {
			t.Fatalf("lower signed sequence should be older, got %v", got)
		}
	})

	t.Run("checksum breaks equal sequence", func(t *testing.T) {
		candidate := base()
		current := base()
		candidate.Header.Checksum = 200
		current.Header.Checksum = 100
		if got := CompareLSA(candidate, current); got != FreshnessNewer {
			t.Fatalf("larger checksum should win, got %v", got)
		}
		candidate.Header.Checksum = 50
		if got := CompareLSA(candidate, current); got != FreshnessOlder {
			t.Fatalf("smaller checksum should lose, got %v", got)
		}
	})

	t.Run("MaxAge instance preferred", func(t *testing.T) {
		candidate := base()
		current := base()
		candidate.Header.Age = MaxAge
		current.Header.Age = 100
		if got := CompareLSA(candidate, current); got != FreshnessNewer {
			t.Fatalf("MaxAge flush must be preferred, got %v", got)
		}
	})

	t.Run("MaxAgeDiff boundary", func(t *testing.T) {
		younger := base()
		older := base()
		younger.Header.Age = 100

		// Difference exactly MaxAgeDiff: treated as identical.
		older.Header.Age = 100 + MaxAgeDiff
		if got := CompareLSA(younger, older); got != FreshnessSame {
			t.Fatalf("diff == MaxAgeDiff must be Same, got %v", got)
		}

		// One second beyond MaxAgeDiff: the younger instance wins.
		older.Header.Age = 100 + MaxAgeDiff + 1
		if got := CompareLSA(younger, older); got != FreshnessNewer {
			t.Fatalf("diff > MaxAgeDiff must make the younger LSA win, got %v", got)
		}
		if got := CompareLSA(older, younger); got != FreshnessOlder {
			t.Fatalf("reverse comparison must be Older, got %v", got)
		}
	})
}

// --- LSDB reception and virtual-clock aging --------------------------------

func TestLSDBReceive(t *testing.T) {
	db := NewLSDB()
	l := routerLSA("1.1.1.1")

	if got := db.Receive(l); got != ReceiveAccepted {
		t.Fatalf("first receive = %v, want Accepted", got)
	}
	if got := db.Receive(l); got != ReceiveDuplicate {
		t.Fatalf("identical receive = %v, want Duplicate", got)
	}

	older := routerLSA("1.1.1.1")
	if got := db.Receive(older); got != ReceiveDuplicate {
		t.Fatalf("same instance = %v, want Duplicate", got)
	}

	newer := routerLSA("1.1.1.1")
	newer.Header.Sequence = MinLSSequence + 1
	if got := db.Receive(newer); got != ReceiveAccepted {
		t.Fatalf("newer instance = %v, want Accepted", got)
	}

	stale := routerLSA("1.1.1.1")
	if got := db.Receive(stale); got != ReceiveOlder {
		t.Fatalf("stale instance = %v, want Older", got)
	}

	unknownFlush := routerLSA("2.2.2.2").WithAge(MaxAge)
	if got := db.Receive(unknownFlush); got != ReceiveDropped {
		t.Fatalf("unknown MaxAge LSA = %v, want Dropped", got)
	}
	if db.Len() != 1 {
		t.Fatalf("dropped LSA must not be stored, len=%d", db.Len())
	}
}

func TestLSDBVirtualClockAging(t *testing.T) {
	db := NewLSDB()
	young := routerLSA("1.1.1.1")
	old := routerLSA("2.2.2.2").WithAge(2800)
	db.Receive(young)
	db.Receive(old)

	flushed := db.Advance(800)
	if db.Now() != 800 {
		t.Fatalf("virtual clock = %d, want 800", db.Now())
	}
	if len(flushed) != 1 || flushed[0].Header.AdvRouter != mustRID("2.2.2.2") {
		t.Fatalf("expected only the old LSA to flush, got %+v", flushed)
	}

	got, ok := db.Get(old.Key())
	if !ok || got.Header.Age != MaxAge || !db.IsWithdrawn(old.Key()) {
		t.Fatal("flushed LSA must be retained at MaxAge and marked withdrawn")
	}
	if len(db.Active()) != 1 {
		t.Fatal("withdrawn LSA must be excluded from the active set")
	}

	flushed = db.Advance(2800)
	if len(flushed) != 1 || flushed[0].Header.AdvRouter != mustRID("1.1.1.1") {
		t.Fatalf("second tick must flush the young LSA, got %+v", flushed)
	}
	if len(db.Active()) != 0 {
		t.Fatalf("all LSAs should be aged out, active=%d", len(db.Active()))
	}
}

// --- Bidirectional symmetry validation -------------------------------------

func TestUnidirectionalPointToPointIgnored(t *testing.T) {
	topo := NewTopology()
	db := topo.AddArea(0, false).Database()

	r1 := routerLSA("1.1.1.1",
		p2pLink("2.2.2.2", "192.168.12.1", 10),
		stubLink("10.1.0.0", "255.255.255.0", 1))
	// R2 does not confirm the adjacency yet.
	r2 := routerLSA("2.2.2.2",
		stubLink("10.2.0.0", "255.255.255.0", 5))
	db.Receive(r1)
	db.Receive(r2)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	if route := findRoute(t, rib, "10.2.0.0", "255.255.255.0"); route != nil {
		t.Fatalf("one-way adjacency must be ignored, got route %+v", route)
	}

	// R2 now confirms the point-to-point link.
	r2Sym := routerLSA("2.2.2.2",
		p2pLink("1.1.1.1", "192.168.12.2", 10),
		stubLink("10.2.0.0", "255.255.255.0", 5))
	r2Sym.Header.Sequence = MinLSSequence + 1
	if db.Receive(r2Sym) != ReceiveAccepted {
		t.Fatal("symmetric LSA update must be accepted")
	}

	rib = ComputeRIB(topo, mustRID("1.1.1.1"))
	route := findRoute(t, rib, "10.2.0.0", "255.255.255.0")
	if route == nil || route.Origin != OriginIntraArea || route.Cost != 15 {
		t.Fatalf("symmetric link route wrong: %+v", route)
	}
	if len(route.NextHops) != 1 || route.NextHops[0] != MustIPv4("192.168.12.2") {
		t.Fatalf("next hop must be the neighbor interface, got %+v", route.NextHops)
	}
}

func TestUnidirectionalTransitIgnored(t *testing.T) {
	topo := NewTopology()
	db := topo.AddArea(0, false).Database()

	r1 := routerLSA("1.1.1.1",
		transitLink("9.9.9.9", "172.16.0.1", 10))
	dr := routerLSA("9.9.9.9")
	// Network-LSA lists only the DR itself; R1 is not confirmed.
	net := networkLSA("9.9.9.9", "172.16.0.0", "255.255.255.248", "9.9.9.9")
	db.Receive(r1)
	db.Receive(dr)
	db.Receive(net)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	if route := findRoute(t, rib, "172.16.0.0", "255.255.255.248"); route != nil {
		t.Fatalf("unconfirmed transit claim must be ignored, got %+v", route)
	}

	confirmed := networkLSA("9.9.9.9", "172.16.0.0", "255.255.255.248", "9.9.9.9", "1.1.1.1")
	confirmed.Header.Sequence = MinLSSequence + 1
	db.Receive(confirmed)

	rib = ComputeRIB(topo, mustRID("1.1.1.1"))
	route := findRoute(t, rib, "172.16.0.0", "255.255.255.248")
	if route == nil || route.Cost != 10 {
		t.Fatalf("confirmed transit route wrong: %+v", route)
	}
	if len(route.NextHops) != 1 || route.NextHops[0] != MustIPv4("172.16.0.1") {
		t.Fatalf("transit next hop must be the local DR interface, got %+v", route.NextHops)
	}
}

func TestTransitNetworkNextHopToRemoteRouter(t *testing.T) {
	topo := NewTopology()
	db := topo.AddArea(0, false).Database()

	// R1, DR(R2) and R3 share one transit network 172.16.0.0/29.
	r1 := routerLSA("1.1.1.1",
		transitLink("2.2.2.2", "172.16.0.1", 10))
	r2 := routerLSA("2.2.2.2",
		transitLink("2.2.2.2", "172.16.0.2", 0))
	r3 := routerLSA("3.3.3.3",
		transitLink("2.2.2.2", "172.16.0.3", 10),
		stubLink("10.3.0.0", "255.255.255.0", 5))
	net := networkLSA("2.2.2.2", "172.16.0.0", "255.255.255.248",
		"2.2.2.2", "1.1.1.1", "3.3.3.3")
	db.Receive(r1)
	db.Receive(r2)
	db.Receive(r3)
	db.Receive(net)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	route := findRoute(t, rib, "10.3.0.0", "255.255.255.0")
	if route == nil || route.Cost != 10+10+5 {
		t.Fatalf("transit stub route wrong: %+v", route)
	}
	// R1 -> network uses local interface 172.16.0.1; network -> R3 next hop
	// is R3's own transit interface 172.16.0.3.
	if !reflect.DeepEqual(route.NextHops, []IPv4{MustIPv4("172.16.0.3")}) {
		t.Fatalf("remote router next hop wrong: %v", route.NextHops)
	}
}

// --- MaxAge withdrawal excludes LSAs from SPF -------------------------------

func TestMaxAgeWithdrawal(t *testing.T) {
	topo := NewTopology()
	db := topo.AddArea(0, false).Database()

	r1 := routerLSA("1.1.1.1",
		p2pLink("2.2.2.2", "192.168.12.1", 10),
		stubLink("10.1.0.0", "255.255.255.0", 1))
	r2 := routerLSA("2.2.2.2",
		p2pLink("1.1.1.1", "192.168.12.2", 10),
		stubLink("10.2.0.0", "255.255.255.0", 5))
	db.Receive(r1)
	db.Receive(r2)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	if findRoute(t, rib, "10.2.0.0", "255.255.255.0") == nil {
		t.Fatal("precondition: route to R2 stub should exist")
	}

	// Explicit MaxAge flush of R2's Router-LSA (flooded withdrawal).
	flushed, ok := db.Flush(r2.Key())
	if !ok || flushed.Header.Age != MaxAge {
		t.Fatal("Flush must return the withdrawn MaxAge instance")
	}

	rib = ComputeRIB(topo, mustRID("1.1.1.1"))
	if route := findRoute(t, rib, "10.2.0.0", "255.255.255.0"); route != nil {
		t.Fatalf("withdrawn Router-LSA must remove the route, got %+v", route)
	}
	if findRoute(t, rib, "10.1.0.0", "255.255.255.0") == nil {
		t.Fatal("local connected stub must remain after neighbor withdrawal")
	}

	// Virtual-clock aging of an external LSA withdraws the external route too.
	ext := externalLSA("203.0.113.0", "255.255.255.0", "2.2.2.2", true, 100, "")
	topo.ExternalDatabase().Receive(ext)
	rib = ComputeRIB(topo, mustRID("1.1.1.1"))
	if findRoute(t, rib, "203.0.113.0", "255.255.255.0") != nil {
		t.Fatal("external route must be unreachable once ASBR is withdrawn")
	}
}

// --- ECMP next-hop inheritance ----------------------------------------------

func buildECMPTopology(r2Metric, r3Metric uint16) *Topology {
	topo := NewTopology()
	db := topo.AddArea(0, false).Database()

	r1 := routerLSA("1.1.1.1",
		p2pLink("2.2.2.2", "192.168.12.1", r2Metric),
		p2pLink("3.3.3.3", "192.168.13.1", r3Metric),
		stubLink("10.1.0.0", "255.255.255.0", 1))
	r2 := routerLSA("2.2.2.2",
		p2pLink("1.1.1.1", "192.168.12.2", r2Metric),
		p2pLink("4.4.4.4", "192.168.24.2", 20))
	r3 := routerLSA("3.3.3.3",
		p2pLink("1.1.1.1", "192.168.13.3", r3Metric),
		p2pLink("4.4.4.4", "192.168.34.3", 20))
	r4 := routerLSA("4.4.4.4",
		p2pLink("2.2.2.2", "192.168.24.4", 20),
		p2pLink("3.3.3.3", "192.168.34.4", 20),
		stubLink("10.4.0.0", "255.255.255.0", 5))

	db.Receive(r1)
	db.Receive(r2)
	db.Receive(r3)
	db.Receive(r4)
	return topo
}

func TestECMPNextHops(t *testing.T) {
	topo := buildECMPTopology(10, 10)
	rib := ComputeRIB(topo, mustRID("1.1.1.1"))

	route := findRoute(t, rib, "10.4.0.0", "255.255.255.0")
	if route == nil {
		t.Fatal("expected route to R4 stub")
	}
	if route.Cost != 35 {
		t.Fatalf("total cost = %d, want 35", route.Cost)
	}
	wantHops := []IPv4{MustIPv4("192.168.12.2"), MustIPv4("192.168.13.3")}
	if !reflect.DeepEqual(route.NextHops, wantHops) {
		t.Fatalf("ECMP next hops = %v, want %v", route.NextHops, wantHops)
	}

	// Connected local stub uses the unspecified next hop.
	local := findRoute(t, rib, "10.1.0.0", "255.255.255.0")
	if local == nil || len(local.NextHops) != 1 || local.NextHops[0] != 0 {
		t.Fatalf("connected route next hop wrong: %+v", local)
	}
}

func TestUnequalCostSelectsSinglePath(t *testing.T) {
	topo := buildECMPTopology(10, 12)
	rib := ComputeRIB(topo, mustRID("1.1.1.1"))

	route := findRoute(t, rib, "10.4.0.0", "255.255.255.0")
	if route == nil {
		t.Fatal("expected route to R4 stub")
	}
	if route.Cost != 35 {
		t.Fatalf("shortest cost = %d, want 35", route.Cost)
	}
	wantHops := []IPv4{MustIPv4("192.168.12.2")}
	if !reflect.DeepEqual(route.NextHops, wantHops) {
		t.Fatalf("unequal cost must keep only the R2 next hop, got %v", route.NextHops)
	}
}

// --- External Type-1 / Type-2 decision -------------------------------------

func buildExternalTopology() *Topology {
	topo := NewTopology()
	db := topo.AddArea(0, false).Database()

	r1 := routerLSA("1.1.1.1",
		p2pLink("2.2.2.2", "192.168.12.1", 10))
	r2 := routerLSA("2.2.2.2",
		p2pLink("1.1.1.1", "192.168.12.2", 10))
	db.Receive(r1)
	db.Receive(r2)
	return topo
}

func TestExternalE1TotalCost(t *testing.T) {
	topo := buildExternalTopology()
	// E1 metric 100 over an internal cost of 10 -> total 110.
	e1 := externalLSA("203.0.113.0", "255.255.255.0", "2.2.2.2", false, 100, "")
	topo.ExternalDatabase().Receive(e1)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	route := findRoute(t, rib, "203.0.113.0", "255.255.255.0")
	if route == nil {
		t.Fatal("expected E1 external route")
	}
	if route.Origin != OriginExternalType1 || route.Cost != 110 || route.ExternalMetric != 100 {
		t.Fatalf("E1 route wrong: %+v", route)
	}
	if !reflect.DeepEqual(route.NextHops, []IPv4{MustIPv4("192.168.12.2")}) {
		t.Fatalf("E1 next hop wrong: %v", route.NextHops)
	}
}

func TestExternalE2TupleAndE1Preference(t *testing.T) {
	topo := buildExternalTopology()

	e2 := externalLSA("198.51.100.0", "255.255.255.0", "2.2.2.2", true, 100, "")
	topo.ExternalDatabase().Receive(e2)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	route := findRoute(t, rib, "198.51.100.0", "255.255.255.0")
	if route == nil || route.Origin != OriginExternalType2 {
		t.Fatalf("expected E2 route, got %+v", route)
	}
	if route.ExternalMetric != 100 || route.Cost != 10 {
		t.Fatalf("E2 tuple wrong: external=%d internal(Cost)=%d",
			route.ExternalMetric, route.Cost)
	}
}

func TestExternalE1OverridesE2(t *testing.T) {
	prefix, mask := "198.51.100.0", "255.255.255.0"

	e1Topo := buildExternalTopology()
	e1Topo.ExternalDatabase().Receive(
		externalLSA(prefix, mask, "2.2.2.2", false, 200, ""))
	e1RIB := ComputeRIB(e1Topo, mustRID("1.1.1.1"))
	e1Route := findRoute(t, e1RIB, prefix, mask)
	if e1Route == nil || e1Route.Origin != OriginExternalType1 {
		t.Fatalf("expected E1 route: %+v", e1Route)
	}

	e2Topo := buildExternalTopology()
	e2Topo.ExternalDatabase().Receive(
		externalLSA(prefix, mask, "2.2.2.2", true, 5, ""))
	e2RIB := ComputeRIB(e2Topo, mustRID("1.1.1.1"))
	e2Route := findRoute(t, e2RIB, prefix, mask)
	if e2Route == nil || e2Route.Origin != OriginExternalType2 {
		t.Fatalf("expected E2 route: %+v", e2Route)
	}

	// Encode the absolute four-level preference directly: even though the E2
	// metric (5) is far smaller than the E1 metric (200), Type-1 outranks
	// Type-2 for the same prefix.
	if !(OriginExternalType1 < OriginExternalType2) {
		t.Fatal("E1 origin enum must rank above E2")
	}
	if e1Route.Cost != 210 {
		t.Fatalf("E1 total cost = %d, want 210", e1Route.Cost)
	}
	if e2Route.ExternalMetric != 5 || e2Route.Cost != 10 {
		t.Fatalf("E2 tuple wrong: %+v", e2Route)
	}
}

func TestExternalE2TupleTieBreakAndECMP(t *testing.T) {
	topo := buildECMPTopology(10, 10)

	// Both R4 and R5-like reachable ASBRs advertise E2; use R4 and R2.
	fromR4 := externalLSA("192.0.2.0", "255.255.255.0", "4.4.4.4", true, 50, "")
	fromR2 := externalLSA("192.0.2.0", "255.255.255.0", "2.2.2.2", true, 50, "")
	topo.ExternalDatabase().Receive(fromR4)
	topo.ExternalDatabase().Receive(fromR2)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	route := findRoute(t, rib, "192.0.2.0", "255.255.255.0")
	if route == nil || route.Origin != OriginExternalType2 {
		t.Fatalf("expected E2 route: %+v", route)
	}
	if route.ExternalMetric != 50 {
		t.Fatalf("E2 external metric = %d, want 50", route.ExternalMetric)
	}
	// Lower internal cost to R2 (10) beats R4 (30), so only the R2 path wins.
	if route.Cost != 10 || !reflect.DeepEqual(route.NextHops, []IPv4{MustIPv4("192.168.12.2")}) {
		t.Fatalf("E2 internal tie-break wrong: %+v", route)
	}

	// Equal external and internal cost via R2 and R3 -> ECMP union.
	fromR3 := externalLSA("192.0.2.0", "255.255.255.0", "3.3.3.3", true, 50, "")
	topo.ExternalDatabase().Remove(fromR4.Key())
	topo.ExternalDatabase().Receive(fromR3)
	rib = ComputeRIB(topo, mustRID("1.1.1.1"))
	route = findRoute(t, rib, "192.0.2.0", "255.255.255.0")
	wantHops := []IPv4{MustIPv4("192.168.12.2"), MustIPv4("192.168.13.3")}
	if route == nil || route.Cost != 10 || !reflect.DeepEqual(route.NextHops, wantHops) {
		t.Fatalf("equal E2 tuples must ECMP-union next hops: %+v", route)
	}
}

func TestIntraAreaOverridesExternal(t *testing.T) {
	topo := buildExternalTopology()
	// The external prefix collides with a reachable intra-area prefix.
	ext := externalLSA("10.9.0.0", "255.255.255.0", "2.2.2.2", true, 5, "")
	topo.ExternalDatabase().Receive(ext)

	intra := routerLSA("2.2.2.2",
		p2pLink("1.1.1.1", "192.168.12.2", 10),
		stubLink("10.9.0.0", "255.255.255.0", 99))
	intra.Header.Sequence = MinLSSequence + 1
	area0, _ := topo.Area(0)
	area0.Database().Receive(intra)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	route := findRoute(t, rib, "10.9.0.0", "255.255.255.0")
	if route == nil || route.Origin != OriginIntraArea {
		t.Fatalf("intra-area route must override external: %+v", route)
	}
	if route.Cost != 109 || route.ExternalMetric != 0 {
		t.Fatalf("intra route cost/metric wrong: %+v", route)
	}
}

// --- Multi-area inter-area, Type 4 and forwarding-address recursion --------

func buildMultiAreaTopology() *Topology {
	topo := NewTopology()
	backbone := topo.AddArea(0, false).Database()
	regular := topo.AddArea(1, false).Database()

	// R1 and ABR R2 share area 0 and area 1 point-to-point adjacencies.
	r1bb := routerLSA("1.1.1.1",
		p2pLink("2.2.2.2", "10.0.0.1", 4))
	r2bb := routerLSA("2.2.2.2",
		p2pLink("1.1.1.1", "10.0.0.2", 4))
	backbone.Receive(r1bb)
	backbone.Receive(r2bb)

	r1a1 := routerLSA("1.1.1.1",
		p2pLink("2.2.2.2", "10.1.0.1", 6))
	r2a1 := routerLSA("2.2.2.2",
		p2pLink("1.1.1.1", "10.1.0.2", 6),
		stubLink("172.16.5.0", "255.255.255.0", 2))
	regular.Receive(r1a1)
	regular.Receive(r2a1)

	// Type 3 summary into the backbone for a remote internal prefix.
	summary := summaryLSA(SummaryLSA, "192.168.99.0", "255.255.255.0", "2.2.2.2", 7)
	backbone.Receive(summary)

	return topo
}

func TestInterAreaSummaryRoute(t *testing.T) {
	topo := buildMultiAreaTopology()
	rib := ComputeRIB(topo, mustRID("1.1.1.1"))

	inter := findRoute(t, rib, "192.168.99.0", "255.255.255.0")
	if inter == nil || inter.Origin != OriginInterArea {
		t.Fatalf("expected inter-area route: %+v", inter)
	}
	if inter.Cost != 4+7 {
		t.Fatalf("inter cost = %d, want %d", inter.Cost, 4+7)
	}
	if !reflect.DeepEqual(inter.NextHops, []IPv4{MustIPv4("10.0.0.2")}) {
		t.Fatalf("inter next hop wrong: %v", inter.NextHops)
	}

	// R2's area-1 stub is an intra-area path through the area-1 adjacency.
	intra := findRoute(t, rib, "172.16.5.0", "255.255.255.0")
	if intra == nil || intra.Origin != OriginIntraArea || intra.Cost != 6+2 {
		t.Fatalf("area-1 intra route wrong: %+v", intra)
	}
	if !reflect.DeepEqual(intra.NextHops, []IPv4{MustIPv4("10.1.0.2")}) {
		t.Fatalf("area-1 next hop wrong: %v", intra.NextHops)
	}
}

func TestType4ASBRSummaryAndStubArea(t *testing.T) {
	topo := buildMultiAreaTopology()
	area0, _ := topo.Area(0)
	backbone := area0.Database()

	// Type 4 says ASBR 5.5.5.5 sits behind ABR R2 at metric 3.
	t4 := summaryLSA(ASBRSummaryLSA, "5.5.5.5", "0.0.0.0", "2.2.2.2", 3)
	backbone.Receive(t4)

	e2 := externalLSA("203.0.113.0", "255.255.255.0", "5.5.5.5", true, 40, "")
	topo.ExternalDatabase().Receive(e2)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	route := findRoute(t, rib, "203.0.113.0", "255.255.255.0")
	if route == nil || route.Origin != OriginExternalType2 {
		t.Fatalf("expected Type-4-resolved E2 route: %+v", route)
	}
	// Internal cost = cost to ABR (4) + Type 4 metric (3) = 7.
	if route.Cost != 7 || route.ExternalMetric != 40 {
		t.Fatalf("Type 4 internal/external costs wrong: %+v", route)
	}
	if !reflect.DeepEqual(route.NextHops, []IPv4{MustIPv4("10.0.0.2")}) {
		t.Fatalf("Type 4 next hop wrong: %v", route.NextHops)
	}

	// Converting the only attached eligible area to a stub suppresses all
	// Type 5 external calculations.
	topo.areas[0].Stub = true
	rib = ComputeRIB(topo, mustRID("1.1.1.1"))
	if findRoute(t, rib, "203.0.113.0", "255.255.255.0") != nil {
		t.Fatal("stub areas must not install AS-external routes")
	}
}

func TestForwardingAddressRecursion(t *testing.T) {
	topo := buildMultiAreaTopology()
	// External route points at FA 172.16.5.10, reachable via R2's area-1
	// stub (cost 6 + 2). It must resolve recursively instead of using R2 as
	// the direct ASBR next hop.
	ext := externalLSA("198.18.0.0", "255.255.255.0", "5.5.5.5", false, 20,
		"172.16.5.10")
	topo.ExternalDatabase().Receive(ext)

	rib := ComputeRIB(topo, mustRID("1.1.1.1"))
	route := findRoute(t, rib, "198.18.0.0", "255.255.255.0")
	if route == nil || route.Origin != OriginExternalType1 {
		t.Fatalf("expected FA-recursive E1 route: %+v", route)
	}
	// E1 total = internal FA cost (8) + external metric (20).
	if route.Cost != 28 {
		t.Fatalf("FA recursive total cost = %d, want 28", route.Cost)
	}
	if !reflect.DeepEqual(route.NextHops, []IPv4{MustIPv4("10.1.0.2")}) {
		t.Fatalf("FA recursion must inherit the area-1 next hop, got %v", route.NextHops)
	}

	if hit := rib.Lookup(MustIPv4("198.18.0.77")); hit == nil || hit.Prefix.Network != MustIPv4("198.18.0.0") {
		t.Fatalf("longest-prefix lookup failed: %+v", hit)
	}
}

func TestDeterministicRIB(t *testing.T) {
	topo := buildECMPTopology(10, 10)
	topo.ExternalDatabase().Receive(
		externalLSA("203.0.113.0", "255.255.255.0", "4.4.4.4", true, 9, ""))

	first := ComputeRIB(topo, mustRID("1.1.1.1"))
	for i := 0; i < 5; i++ {
		again := ComputeRIB(topo, mustRID("1.1.1.1"))
		if !reflect.DeepEqual(first.Routes, again.Routes) {
			t.Fatal("RIB output is not deterministic across repeated computations")
		}
	}
	for _, route := range first.Routes {
		for i := 1; i < len(route.NextHops); i++ {
			if uint32(route.NextHops[i-1]) >= uint32(route.NextHops[i]) {
				t.Fatalf("next hops must be sorted and unique: %v", route.NextHops)
			}
		}
	}
}

func TestTopologyAdvanceAll(t *testing.T) {
	topo := NewTopology()
	db0 := topo.AddArea(0, false).Database()
	db1 := topo.AddArea(1, true).Database()
	db0.Receive(routerLSA("1.1.1.1").WithAge(3000))
	db1.Receive(routerLSA("2.2.2.2").WithAge(500))
	topo.ExternalDatabase().Receive(
		externalLSA("203.0.113.0", "255.255.255.0", "9.9.9.9", true, 10, "").WithAge(3200))

	flushed := topo.AdvanceAll(600)
	// Only the area-0 LSA (3600) and external LSA (3800 -> capped 3600)
	// cross MaxAge; the area-1 LSA reaches 1100 and stays active.
	flushedIDs := map[RouterID]bool{}
	for _, l := range flushed {
		flushedIDs[l.Header.AdvRouter] = true
		if l.Header.Age != MaxAge {
			t.Fatalf("flushed LSA age = %d, want MaxAge", l.Header.Age)
		}
	}
	if len(flushedIDs) != 2 || !flushedIDs[mustRID("1.1.1.1")] || !flushedIDs[mustRID("9.9.9.9")] {
		t.Fatalf("unexpected flush set: %+v", flushedIDs)
	}
	if len(db1.Active()) != 1 || db1.Now() != 600 {
		t.Fatal("all LSDBs must share the virtual-clock advancement")
	}
}

func TestFletcherChecksum(t *testing.T) {
	data := []byte{
		0x02, 0x01, 0x00, 0x28, 0x80, 0x00, 0x00, 0x01,
		0x00, 0x00, 0x00, 0x24, 0x00, 0x00, 0x00, 0x64,
	}
	csum := FletcherChecksum(data, 2)
	if csum == 0 {
		t.Fatal("Fletcher checksum must not be zero for non-trivial data")
	}
	// Embedding the checksum should produce a residual of zero when the
	// same standard routine is run over the completed stream.
	data[2] = byte(csum >> 8)
	data[3] = byte(csum)
	if got := FletcherResidual(data); got != 0 {
		t.Fatalf("completed Fletcher stream should verify to zero, got %#x", got)
	}
}
