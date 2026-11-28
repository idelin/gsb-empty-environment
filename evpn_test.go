package evpn

import (
	"bytes"
	"net/netip"
	"sync"
	"testing"
	"time"
)

type fakeClock struct {
	mu sync.Mutex
	t  time.Time
}

func newFakeClock() *fakeClock {
	return &fakeClock{t: time.Unix(1_700_000_000, 0)}
}

func (c *fakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.t
}

func (c *fakeClock) Advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.t = c.t.Add(d)
}

func ip(s string) netip.Addr { return MustParseIP(s) }

func TestNLRIRoundTripAllTypes(t *testing.T) {
	rd := MustParseRD("65000:100")
	esi := MustParseESI("00:11:22:33:44:55:66:77:88:99")
	mac := MustParseMAC("02:00:00:00:00:01")

	ad := NewADRoute(ip("10.0.0.1"), esi, 0, 10001)
	ad.RD = rd
	macRoute := NewMACRoute(ip("10.0.0.1"), 100, mac, 10001)
	macRoute.RD = rd
	macRoute.ESI = esi
	macRoute.IP = ip("192.0.2.10")
	imet := NewIMETRoute(ip("10.0.0.1"), 100, 10001)
	imet.RD = rd
	p4 := NewIPPrefixRoute(ip("10.0.0.1"), netip.MustParsePrefix("192.0.2.0/24"), ip("192.0.2.1"), 10002)
	p4.RD = rd
	p4.ESI = esi
	p6 := NewIPPrefixRoute(ip("2001:db8::1"), netip.MustParsePrefix("2001:db8:1::/64"), ip("2001:db8:1::1"), 10003)
	p6.RD = rd

	for _, want := range []Route{ad, macRoute, imet, p4, p6} {
		encoded, err := MarshalNLRI(want)
		if err != nil {
			t.Fatalf("marshal %s: %v", want.Type, err)
		}
		got, err := ParseNLRI(encoded)
		if err != nil {
			t.Fatalf("parse %s: %v", want.Type, err)
		}
		if len(got) != 1 {
			t.Fatalf("got %d routes, want 1", len(got))
		}
		compareRouteWire(t, want, got[0])
	}

	var concatenated []byte
	for _, r := range []Route{ad, macRoute, imet, p4, p6} {
		encoded, err := MarshalNLRI(r)
		if err != nil {
			t.Fatal(err)
		}
		concatenated = append(concatenated, encoded...)
	}
	parsed, err := ParseNLRI(concatenated)
	if err != nil {
		t.Fatal(err)
	}
	if len(parsed) != 5 {
		t.Fatalf("parsed %d routes, want 5", len(parsed))
	}
}

func compareRouteWire(t *testing.T, want, got Route) {
	t.Helper()
	if want.Type != got.Type || want.RD != got.RD || want.ESI != got.ESI || want.EthTag != got.EthTag {
		t.Fatalf("header mismatch: want %s got %s", want, got)
	}
	switch want.Type {
	case RouteTypeEthernetAutoDiscovery:
		if want.Label != got.Label {
			t.Fatalf("label mismatch: want %d got %d", want.Label, got.Label)
		}
	case RouteTypeMACIPAdvertisement:
		if want.MAC != got.MAC || normalizeAddr(want.IP) != got.IP || want.Label != got.Label {
			t.Fatalf("MAC/IP mismatch: want %s got %s", want, got)
		}
	case RouteTypeInclusiveMulticast:
		if normalizeAddr(want.Origin) != got.Origin || want.Label != got.Label {
			t.Fatalf("IMET mismatch: want %s got %s", want, got)
		}
	case RouteTypeIPPrefix:
		if PrefixOf(want.Prefix) != got.Prefix || normalizeAddr(want.GatewayIP) != got.GatewayIP || want.Label != got.Label {
			t.Fatalf("prefix mismatch: want %s got %s", want, got)
		}
	}
}

func TestBGPUpdateMobilityRoundTrip(t *testing.T) {
	nh := ip("10.0.0.9")
	mac := MustParseMAC("02:00:00:00:00:aa")
	r := NewMACRoute(nh, 200, mac, 20001)
	r.ESI = MustParseESI("100")
	r.IP = ip("192.0.2.55")
	r.Mobility = NewMACMobility(17, true)

	msg, err := MarshalBGPUpdate(nh, []Route{r}, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(msg) < 19 || msg[18] != 2 {
		t.Fatalf("not a BGP UPDATE: %x", msg)
	}
	update, err := ParseBGPUpdate(msg)
	if err != nil {
		t.Fatal(err)
	}
	if update.NextHop != nh {
		t.Fatalf("next hop = %s, want %s", update.NextHop, nh)
	}
	if len(update.Routes) != 1 {
		t.Fatalf("got %d routes", len(update.Routes))
	}
	got := update.Routes[0]
	if got.MAC != mac || !got.Mobility.Sticky || got.Mobility.Seq != 17 || !got.Mobility.Present {
		t.Fatalf("bad parsed route: %+v", got)
	}

	withdraw, err := MarshalBGPUpdate(nh, nil, []Route{r})
	if err != nil {
		t.Fatal(err)
	}
	peer := ip("10.0.0.10")
	parsedWithdraw, err := ParseBGPUpdateFrom(withdraw, peer)
	if err != nil {
		t.Fatal(err)
	}
	if len(parsedWithdraw.Withdrawals) != 1 {
		t.Fatalf("got %d withdrawals", len(parsedWithdraw.Withdrawals))
	}
	if parsedWithdraw.Withdrawals[0].Origin != peer {
		t.Fatalf("withdrawal origin = %s, want peer %s", parsedWithdraw.Withdrawals[0].Origin, peer)
	}
}

func TestHotMigrationSequenceAndOldPathWithdrawal(t *testing.T) {
	clock := newFakeClock()
	cp := NewControlPlane(Config{
		MigrationWindow: time.Minute,
		MaxMigrations:   10,
		Now:             clock.Now,
	})
	a, b, c := ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3")
	mac := MustParseMAC("02:00:00:00:00:10")

	resA, err := cp.LearnLocal(NewMACRoute(a, 100, mac, 5001))
	if err != nil {
		t.Fatal(err)
	}
	if !resA.Changed || resA.Winner == nil || resA.Winner.Origin != a || resA.Winner.Mobility.Seq != 0 {
		t.Fatalf("initial learn: %+v", resA)
	}

	clock.Advance(time.Second)
	resB, err := cp.LearnLocal(NewMACRoute(b, 100, mac, 5001))
	if err != nil {
		t.Fatal(err)
	}
	if resB.Winner == nil || resB.Winner.Origin != b {
		t.Fatalf("B should win: %+v", resB)
	}
	if resB.Winner.Mobility.Seq != 1 {
		t.Fatalf("seq after first move = %d, want 1", resB.Winner.Mobility.Seq)
	}
	if !resultWithdrewOrigin(resB, a) {
		t.Fatalf("old path from %s was not withdrawn: %+v", a, resB.Withdrawn)
	}

	clock.Advance(time.Second)
	resC, err := cp.LearnLocal(NewMACRoute(c, 100, mac, 5001))
	if err != nil {
		t.Fatal(err)
	}
	if resC.Winner == nil || resC.Winner.Origin != c || resC.Winner.Mobility.Seq != 2 {
		t.Fatalf("C should win with seq 2: %+v", resC)
	}
	if !resultWithdrewOrigin(resC, b) {
		t.Fatalf("old path from %s was not withdrawn", b)
	}

	for _, vtep := range []netip.Addr{a, b, c, ip("10.0.0.4")} {
		state := cp.CompileVTEP(vtep)
		entry, ok := state.LookupMAC(100, mac)
		if !ok {
			t.Fatalf("VTEP %s has no FDB entry", vtep)
		}
		if vtep == c {
			if !entry.Local || len(entry.NextHops) != 0 {
				t.Fatalf("C FDB should be local: %+v", entry)
			}
		} else if len(entry.NextHops) != 1 || entry.NextHops[0] != c {
			t.Fatalf("VTEP %s FDB next hops = %v, want [%s]", vtep, entry.NextHops, c)
		}
	}
	if got := cp.Migrations(100, mac); got != 2 {
		t.Fatalf("migrations = %d, want 2", got)
	}
}

func resultWithdrewOrigin(res Result, origin netip.Addr) bool {
	for _, r := range res.Withdrawn {
		if r.Origin == origin {
			return true
		}
	}
	return false
}

func TestAllActiveSameESISyncDoesNotIncrement(t *testing.T) {
	clock := newFakeClock()
	cp := NewControlPlane(Config{MaxMigrations: 2, MigrationWindow: time.Minute, Now: clock.Now})
	a, b, c := ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3")
	esi := MustParseESI("aa:bb:cc:dd:ee:ff:00:11:22:33")
	mac := MustParseMAC("02:00:00:00:00:20")

	for _, vtep := range []netip.Addr{a, b} {
		if _, err := cp.AddRoute(NewADRoute(vtep, esi, 0, 5002)); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := cp.LearnLocal(Route{
		Type:   RouteTypeMACIPAdvertisement,
		Origin: a,
		EthTag: 200,
		MAC:    mac,
		ESI:    esi,
		VNI:    5002,
	}); err != nil {
		t.Fatal(err)
	}
	resB, err := cp.LearnLocal(Route{
		Type:   RouteTypeMACIPAdvertisement,
		Origin: b,
		EthTag: 200,
		MAC:    mac,
		ESI:    esi,
		VNI:    5002,
	})
	if err != nil {
		t.Fatal(err)
	}
	if resB.Winner == nil || resB.Winner.Mobility.Seq != 0 {
		t.Fatalf("partner sync must not increment seq: %+v", resB.Winner)
	}
	if len(resB.Active) != 2 {
		t.Fatalf("active paths = %d, want 2", len(resB.Active))
	}
	if got := cp.Migrations(200, mac); got != 0 {
		t.Fatalf("same-ESI partner sync counted as migration: %d", got)
	}
	state := cp.CompileVTEP(c)
	entry, ok := state.LookupMAC(200, mac)
	if !ok {
		t.Fatal("missing FDB entry")
	}
	if !entry.ECMP || len(entry.NextHops) != 2 || entry.NextHops[0] != a || entry.NextHops[1] != b {
		t.Fatalf("all-active ECMP next hops = %v", entry.NextHops)
	}
}

func TestStickyPreventsHijackAndDetectsConflict(t *testing.T) {
	clock := newFakeClock()
	cp := NewControlPlane(Config{MaxMigrations: 10, MigrationWindow: time.Minute, Now: clock.Now})
	a, b := ip("10.0.0.1"), ip("10.0.0.2")
	mac := MustParseMAC("02:00:00:00:00:30")

	sticky := NewMACRoute(a, 300, mac, 5003)
	sticky.Mobility = NewMACMobility(1, true)
	if _, err := cp.AddRoute(sticky); err != nil {
		t.Fatal(err)
	}
	hijack := NewMACRoute(b, 300, mac, 5003)
	hijack.Mobility = NewMACMobility(100, false)
	res, err := cp.AddRoute(hijack)
	if err != nil {
		t.Fatal(err)
	}
	if res.Winner == nil || res.Winner.Origin != a || !res.Winner.Mobility.Sticky {
		t.Fatalf("sticky path was hijacked: %+v", res.Winner)
	}
	best, ok := cp.BestPath(300, mac)
	if !ok || best.Origin != a {
		t.Fatalf("best path = %+v", best)
	}
	state := cp.CompileVTEP(b)
	entry, ok := state.LookupMAC(300, mac)
	if !ok || len(entry.NextHops) != 1 || entry.NextHops[0] != a {
		t.Fatalf("B FDB should point at sticky owner A: %+v", entry)
	}

	otherSticky := NewMACRoute(b, 300, mac, 5003)
	otherSticky.Mobility = NewMACMobility(101, true)
	conflict, err := cp.AddRoute(otherSticky)
	if err != nil {
		t.Fatal(err)
	}
	if conflict.Warning == "" {
		t.Fatalf("expected sticky conflict warning")
	}
	found := false
	for _, ev := range cp.Warnings() {
		if ev.Kind == EventStickyConflict {
			found = true
		}
	}
	if !found {
		t.Fatal("missing sticky conflict event")
	}
}

func TestTieBreakByLowestSenderIP(t *testing.T) {
	cp := NewControlPlane(Config{MaxMigrations: 10})
	high, low := ip("10.0.0.9"), ip("10.0.0.2")
	mac := MustParseMAC("02:00:00:00:00:40")
	rHigh := NewMACRoute(high, 400, mac, 5004)
	rHigh.Mobility = NewMACMobility(5, false)
	rLow := NewMACRoute(low, 400, mac, 5004)
	rLow.Mobility = NewMACMobility(5, false)

	if _, err := cp.AddRoute(rHigh); err != nil {
		t.Fatal(err)
	}
	res, err := cp.AddRoute(rLow)
	if err != nil {
		t.Fatal(err)
	}
	if res.Winner == nil || res.Winner.Origin != low {
		t.Fatalf("lower sender IP should win: %+v", res.Winner)
	}
	if !resultWithdrewOrigin(res, high) {
		t.Fatal("higher-IP loser should be withdrawn")
	}
	if !cp.IsDuplicate(400, mac) {
		t.Fatal("equal-sequence cross-ESI advertisement should be flagged duplicate")
	}
}

func TestFlappingFreezeSuppressesAdvertisement(t *testing.T) {
	clock := newFakeClock()
	cp := NewControlPlane(Config{
		MigrationWindow: 30 * time.Second,
		MaxMigrations:   2,
		Now:             clock.Now,
	})
	vteps := []netip.Addr{ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3"), ip("10.0.0.4")}
	mac := MustParseMAC("02:00:00:00:00:50")

	if _, err := cp.LearnLocal(NewMACRoute(vteps[0], 500, mac, 5005)); err != nil {
		t.Fatal(err)
	}
	for i, vtep := range vteps[1:] {
		clock.Advance(time.Second)
		res, err := cp.LearnLocal(NewMACRoute(vtep, 500, mac, 5005))
		if err != nil {
			t.Fatal(err)
		}
		if i < 2 && res.NewlyFrozen {
			t.Fatalf("froze too early after %d migrations", i+1)
		}
		if i == 2 {
			if !res.NewlyFrozen || !res.Frozen {
				t.Fatalf("expected freeze on migration 3: %+v", res)
			}
		}
	}
	if !cp.IsFrozen(500, mac) {
		t.Fatal("MAC not frozen")
	}
	if got := cp.FrozenMACs(); len(got) != 1 || got[0].MAC != mac {
		t.Fatalf("frozen list = %v", got)
	}
	if cp.IsAdvertised(vteps[3], 500, mac) {
		t.Fatal("frozen MAC is still advertised")
	}
	for _, vtep := range vteps {
		state := cp.CompileVTEP(vtep)
		if _, ok := state.LookupMAC(500, mac); ok {
			t.Fatalf("frozen MAC present in FDB of %s", vtep)
		}
	}
	if len(cp.AdvertiseSet(vteps[3])) != 0 {
		t.Fatalf("expected no advertisements from frozen owner")
	}
	if !cp.Unfreeze(500, mac) {
		t.Fatal("unfreeze failed")
	}
	if cp.IsFrozen(500, mac) {
		t.Fatal("still frozen")
	}
	state := cp.CompileVTEP(ip("10.0.0.9"))
	if _, ok := state.LookupMAC(500, mac); !ok {
		t.Fatal("MAC did not return to FDB after unfreeze")
	}
}

func TestMassWithdrawAllActiveFailover(t *testing.T) {
	cp := NewControlPlane(Config{MaxMigrations: 10})
	a, b, c := ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3")
	esi := MustParseESI("1234")
	mac1 := MustParseMAC("02:00:00:00:00:61")
	mac2 := MustParseMAC("02:00:00:00:00:62")

	for _, vtep := range []netip.Addr{a, b} {
		if _, err := cp.AddRoute(NewADRoute(vtep, esi, 0, 6001)); err != nil {
			t.Fatal(err)
		}
		for _, mac := range []MAC{mac1, mac2} {
			if _, err := cp.AddRoute(Route{
				Type:   RouteTypeMACIPAdvertisement,
				Origin: vtep,
				EthTag: 600,
				MAC:    mac,
				ESI:    esi,
				VNI:    6001,
			}); err != nil {
				t.Fatal(err)
			}
		}
	}
	state := cp.CompileVTEP(c)
	for _, mac := range []MAC{mac1, mac2} {
		entry, ok := state.LookupMAC(600, mac)
		if !ok || !entry.ECMP || len(entry.NextHops) != 2 {
			t.Fatalf("pre-withdraw FDB for %s = %+v", mac, entry)
		}
	}
	before := cp.DFCandidates(esi, 600)
	if len(before) != 2 {
		t.Fatalf("DF candidates = %v", before)
	}

	m := cp.WithdrawESI(esi, a)
	if m.Count() != 2 {
		t.Fatalf("mass withdraw affected %d MACs, want 2: %+v", m.Count(), m)
	}
	if m.ADRouts != 1 {
		t.Fatalf("mass withdraw removed %d A-D routes, want 1", m.ADRouts)
	}
	after := cp.DFCandidates(esi, 600)
	if len(after) != 1 || after[0] != b {
		t.Fatalf("DF candidates after withdrawal = %v, want [%s]", after, b)
	}
	state = cp.CompileVTEP(c)
	for _, mac := range []MAC{mac1, mac2} {
		entry, ok := state.LookupMAC(600, mac)
		if !ok || entry.ECMP || len(entry.NextHops) != 1 || entry.NextHops[0] != b {
			t.Fatalf("post-withdraw FDB for %s = %+v", mac, entry)
		}
	}
	masses := cp.MassWithdraws()
	if len(masses) != 1 || masses[0].Count() != 2 {
		t.Fatalf("mass withdraw log = %+v", masses)
	}
}

func TestType1MassWithdrawMarker(t *testing.T) {
	cp := NewControlPlane()
	a, b := ip("10.0.0.1"), ip("10.0.0.2")
	esi := MustParseESI("777")
	mac := MustParseMAC("02:00:00:00:00:70")
	if _, err := cp.AddRoute(NewADRoute(a, esi, 0, 7001)); err != nil {
		t.Fatal(err)
	}
	if _, err := cp.AddRoute(Route{Type: RouteTypeMACIPAdvertisement, Origin: a, EthTag: 700, MAC: mac, ESI: esi, VNI: 7001}); err != nil {
		t.Fatal(err)
	}
	res, err := cp.AddRoute(Route{
		Type:   RouteTypeEthernetAutoDiscovery,
		Origin: a,
		ESI:    esi,
		EthTag: MassWithdrawEthernetTag,
	})
	if err != nil {
		t.Fatal(err)
	}
	if res.MassWithdraw == nil || res.MassWithdraw.Count() != 1 {
		t.Fatalf("mass withdraw marker did not trigger: %+v", res)
	}
	if _, ok := cp.CompileVTEP(b).LookupMAC(700, mac); ok {
		t.Fatal("MAC survived mass withdraw")
	}
}

func TestDFElectionHRWAndMod(t *testing.T) {
	esi := MustParseESI("999")
	candidates := []netip.Addr{ip("10.0.0.3"), ip("10.0.0.1"), ip("10.0.0.2")}

	hrw, err := ElectDF(esi, 100, candidates, DFAlgorithmHRW)
	if err != nil {
		t.Fatal(err)
	}
	hrwAgain, err := ElectDF(esi, 100, candidates, DFAlgorithmHRW)
	if err != nil || hrw != hrwAgain {
		t.Fatalf("HRW is not deterministic: %s vs %s (%v)", hrw, hrwAgain, err)
	}
	if !containsAddr(candidates, hrw) {
		t.Fatalf("HRW result %s not in candidates", hrw)
	}
	hrwWinners := map[netip.Addr]bool{}
	for vlan := uint32(0); vlan < 256; vlan++ {
		w, err := ElectDF(esi, vlan, candidates, DFAlgorithmHRW)
		if err != nil {
			t.Fatal(err)
		}
		hrwWinners[w] = true
	}
	if len(hrwWinners) != 3 {
		t.Fatalf("HRW distribution used %d candidates", len(hrwWinners))
	}

	mod, err := ElectDF(esi, 100, candidates, DFAlgorithmMod)
	if err != nil {
		t.Fatal(err)
	}
	sorted := SortedCandidates(candidates)
	if want := sorted[100%len(sorted)]; mod != want {
		t.Fatalf("Mod winner = %s, want %s", mod, want)
	}

	winners := map[netip.Addr]bool{}
	for vlan := uint32(0); vlan < 128; vlan++ {
		w, err := ElectDF(esi, vlan, candidates, DFAlgorithmMod)
		if err != nil {
			t.Fatal(err)
		}
		winners[w] = true
	}
	if len(winners) != 3 {
		t.Fatalf("mod distribution used %d candidates", len(winners))
	}
}

func containsAddr(list []netip.Addr, want netip.Addr) bool {
	for _, a := range list {
		if a == want {
			return true
		}
	}
	return false
}

func TestBUMDFAndSplitHorizon(t *testing.T) {
	cp := NewControlPlane(Config{DFAlgorithm: DFAlgorithmHRW})
	a, b, c, d := ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3"), ip("10.0.0.4")
	esi := MustParseESI("555")
	const vlan = 800
	for _, vtep := range []netip.Addr{a, b} {
		if _, err := cp.AddRoute(NewADRoute(vtep, esi, 0, 8001)); err != nil {
			t.Fatal(err)
		}
	}
	for _, vtep := range []netip.Addr{a, b, c, d} {
		if _, err := cp.AddRoute(NewIMETRoute(vtep, vlan, 8001)); err != nil {
			t.Fatal(err)
		}
	}
	df, ok := cp.DF(esi, vlan)
	if !ok {
		t.Fatal("no DF")
	}
	var nonDF netip.Addr
	if df == a {
		nonDF = b
	} else {
		nonDF = a
	}

	stateC := cp.CompileVTEP(c)
	bumC := stateC.BUMForVLAN(vlan)
	if len(bumC) != 2 {
		t.Fatalf("ingress C BUM targets = %v, want [%s %s]", bumC, df, d)
	}
	if !bumHas(bumC, d) || !bumHas(bumC, df) || bumHas(bumC, nonDF) {
		t.Fatalf("ingress C BUM targets = %v, want only DF %s and single-homed %s", bumC, df, d)
	}

	stateDF := cp.CompileVTEP(df)
	for _, entry := range stateDF.BUMForVLAN(vlan) {
		if entry.VTEP == nonDF || entry.VTEP == df {
			t.Fatalf("split horizon/DF leak on DF %s: %+v", df, entry)
		}
	}

	stateNonDF := cp.CompileVTEP(nonDF)
	for _, entry := range stateNonDF.BUMForVLAN(vlan) {
		if entry.VTEP == df || entry.VTEP == nonDF {
			t.Fatalf("same-ES partner leaked on %s: %+v", nonDF, entry)
		}
	}
}

func bumHas(entries []BUMEntry, vtep netip.Addr) bool {
	for _, entry := range entries {
		if entry.VTEP == vtep {
			return true
		}
	}
	return false
}

func TestSymmetricIRBTableWithECMP(t *testing.T) {
	cp := NewControlPlane()
	a, b, c, d := ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3"), ip("10.0.0.4")
	esi := MustParseESI("444")
	prefix := netip.MustParsePrefix("192.168.20.0/24")
	other := netip.MustParsePrefix("192.168.30.0/24")

	for _, vtep := range []netip.Addr{a, b} {
		if _, err := cp.AddRoute(NewADRoute(vtep, esi, 0, 9001)); err != nil {
			t.Fatal(err)
		}
		r := NewIPPrefixRoute(vtep, prefix, ip("192.168.20.1"), 9001)
		r.ESI = esi
		r.EthTag = 900
		if _, err := cp.AddRoute(r); err != nil {
			t.Fatal(err)
		}
	}
	r := NewIPPrefixRoute(c, other, ip("192.168.30.1"), 9002)
	r.EthTag = 900
	if _, err := cp.AddRoute(r); err != nil {
		t.Fatal(err)
	}

	state := cp.CompileVTEP(d)
	irb, ok := state.IRBForPrefix(prefix)
	if !ok || !irb.ECMP || len(irb.NextHops) != 2 {
		t.Fatalf("IRB ECMP route = %+v", irb)
	}
	if irb.NextHops[0].VTEP != a || irb.NextHops[1].VTEP != b {
		t.Fatalf("IRB next hops = %+v", irb.NextHops)
	}
	if irb.VNI != 9001 {
		t.Fatalf("IRB VNI = %d, want 9001", irb.VNI)
	}
	irbOther, ok := state.IRBForPrefix(other)
	if !ok || len(irbOther.NextHops) != 1 || irbOther.NextHops[0].VTEP != c {
		t.Fatalf("other IRB route = %+v", irbOther)
	}
	local := cp.CompileVTEP(a)
	irbLocal, ok := local.IRBForPrefix(prefix)
	if !ok || !irbLocal.Local || len(irbLocal.NextHops) != 0 {
		t.Fatalf("local IRB route = %+v", irbLocal)
	}
}

func TestInvalidRoutesRejected(t *testing.T) {
	if _, err := NewControlPlane().AddRoute(Route{Type: RouteTypeMACIPAdvertisement, Origin: ip("10.0.0.1")}); err == nil {
		t.Fatal("route without MAC accepted")
	}
	if _, err := NewControlPlane().AddRoute(Route{Type: RouteTypeEthernetAutoDiscovery, Origin: ip("10.0.0.1")}); err == nil {
		t.Fatal("per-ES route without ESI accepted")
	}
	if _, err := MarshalNLRI(Route{Type: 4, Origin: ip("10.0.0.1")}); err == nil {
		t.Fatal("unknown route type encoded")
	}
}

func TestWireGoldenType1(t *testing.T) {
	// Route type 1, length 25, then RD(8), ESI(10), tag(4), label(3).
	raw := []byte{
		1, 25,
		0, 0, 0xfd, 0xe8, 0, 0, 0, 100,
		0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99,
		0, 0, 0, 0,
		0, 0x27, 0x11,
	}
	routes, err := ParseNLRI(raw)
	if err != nil {
		t.Fatal(err)
	}
	if len(routes) != 1 {
		t.Fatalf("got %d routes", len(routes))
	}
	r := routes[0]
	if r.Type != RouteTypeEthernetAutoDiscovery || r.Label != 10001 || r.EthTag != 0 {
		t.Fatalf("decoded %+v", r)
	}
	round, err := MarshalNLRI(r)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(round, raw) {
		t.Fatalf("round trip mismatch:\n got %x\nwant %x", round, raw)
	}
}
