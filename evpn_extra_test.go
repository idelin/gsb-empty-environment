package evpn

import (
	"net/netip"
	"testing"
	"time"
)

func TestExplicitSequenceAndStaleReAdvertisement(t *testing.T) {
	cp := NewControlPlane(Config{MaxMigrations: 10, MigrationWindow: time.Minute})
	a, b, c := ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3")
	mac := MustParseMAC("02:00:00:00:01:01")

	r := NewMACRoute(a, 1100, mac, 11001)
	r.Mobility = NewMACMobility(10, false)
	if _, err := cp.AddRoute(r); err != nil {
		t.Fatal(err)
	}
	r = NewMACRoute(b, 1100, mac, 11001)
	r.Mobility = NewMACMobility(9, false)
	res, err := cp.AddRoute(r)
	if err != nil {
		t.Fatal(err)
	}
	if res.Winner == nil || res.Winner.Origin != a {
		t.Fatalf("older sequence won: %+v", res.Winner)
	}
	if !resultWithdrewOrigin(res, b) {
		t.Fatal("older cross-ESI path should be withdrawn")
	}

	r = NewMACRoute(c, 1100, mac, 11001)
	r.Mobility = NewMACMobility(11, false)
	res, err = cp.AddRoute(r)
	if err != nil {
		t.Fatal(err)
	}
	if res.Winner == nil || res.Winner.Origin != c || res.Winner.Mobility.Seq != 11 {
		t.Fatalf("newer sequence did not win: %+v", res.Winner)
	}
	if !resultWithdrewOrigin(res, a) {
		t.Fatal("old winner was not withdrawn")
	}

	// A stale re-advertisement from A with its old sequence must not
	// resurrect the withdrawn path.
	r = NewMACRoute(a, 1100, mac, 11001)
	r.Mobility = NewMACMobility(10, false)
	res, err = cp.AddRoute(r)
	if err != nil {
		t.Fatal(err)
	}
	if res.Winner == nil || res.Winner.Origin != c {
		t.Fatalf("stale route resurrected: %+v", res.Winner)
	}
	if _, ok := cp.BestPath(1100, mac); !ok {
		t.Fatal("missing best path")
	}
}

func TestPerEvirtualADWithdrawalIsVLANScoped(t *testing.T) {
	cp := NewControlPlane()
	a, b := ip("10.0.0.1"), ip("10.0.0.2")
	esi := MustParseESI("abc")
	mac100 := MustParseMAC("02:00:00:00:02:01")
	mac200 := MustParseMAC("02:00:00:00:02:02")

	for _, vtep := range []netip.Addr{a, b} {
		if _, err := cp.AddRoute(NewADRoute(vtep, esi, 0, 12001)); err != nil {
			t.Fatal(err)
		}
		if _, err := cp.AddRoute(NewADRoute(vtep, esi, 100, 12001)); err != nil {
			t.Fatal(err)
		}
	}
	for _, item := range []struct {
		vlan uint32
		mac  MAC
	}{{100, mac100}, {200, mac200}} {
		for _, vtep := range []netip.Addr{a, b} {
			if _, err := cp.AddRoute(Route{
				Type:   RouteTypeMACIPAdvertisement,
				Origin: vtep,
				EthTag: item.vlan,
				MAC:    item.mac,
				ESI:    esi,
				VNI:    12001,
			}); err != nil {
				t.Fatal(err)
			}
		}
	}
	m := cp.WithdrawESIForVLAN(esi, a, 100)
	if m.Count() != 1 || m.VLAN != 100 {
		t.Fatalf("per-EVI mass withdraw = %+v", m)
	}
	state := cp.CompileVTEP(ip("10.0.0.3"))
	if entry, ok := state.LookupMAC(100, mac100); !ok || len(entry.NextHops) != 1 || entry.NextHops[0] != b {
		t.Fatalf("VLAN 100 did not fail over: %+v", entry)
	}
	if entry, ok := state.LookupMAC(200, mac200); !ok || len(entry.NextHops) != 2 {
		t.Fatalf("VLAN 200 should remain ECMP: %+v", entry)
	}
}

func TestMigrationWindowPrunesOldEvents(t *testing.T) {
	clock := newFakeClock()
	cp := NewControlPlane(Config{
		MigrationWindow: 5 * time.Second,
		MaxMigrations:   2,
		Now:             clock.Now,
	})
	vteps := []netip.Addr{ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3"), ip("10.0.0.4")}
	mac := MustParseMAC("02:00:00:00:03:01")
	if _, err := cp.LearnLocal(NewMACRoute(vteps[0], 1300, mac, 13001)); err != nil {
		t.Fatal(err)
	}
	for i := 1; i <= 2; i++ {
		clock.Advance(time.Second)
		if _, err := cp.LearnLocal(NewMACRoute(vteps[i], 1300, mac, 13001)); err != nil {
			t.Fatal(err)
		}
	}
	if cp.IsFrozen(1300, mac) {
		t.Fatal("froze at exactly N migrations")
	}
	clock.Advance(10 * time.Second)
	if _, err := cp.LearnLocal(NewMACRoute(vteps[3], 1300, mac, 13001)); err != nil {
		t.Fatal(err)
	}
	if cp.IsFrozen(1300, mac) {
		t.Fatal("old migrations were not pruned from the window")
	}
}

func TestPerEVIADRouteLimitsDFCandidatesByVLAN(t *testing.T) {
	cp := NewControlPlane(Config{DFAlgorithm: DFAlgorithmMod})
	a, b, c := ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3")
	esi := MustParseESI("d00d")
	if _, err := cp.AddRoute(NewADRoute(a, esi, 0, 14001)); err != nil {
		t.Fatal(err)
	}
	if _, err := cp.AddRoute(NewADRoute(b, esi, 0, 14001)); err != nil {
		t.Fatal(err)
	}
	if _, err := cp.AddRoute(NewADRoute(c, esi, 100, 14001)); err != nil {
		t.Fatal(err)
	}
	candidates100 := cp.DFCandidates(esi, 100)
	if len(candidates100) != 3 {
		t.Fatalf("VLAN 100 candidates = %v", candidates100)
	}
	candidates200 := cp.DFCandidates(esi, 200)
	if len(candidates200) != 2 {
		t.Fatalf("VLAN 200 candidates = %v", candidates200)
	}
}

func TestBUMWildcardIMETRoute(t *testing.T) {
	cp := NewControlPlane()
	a, b, c := ip("10.0.0.1"), ip("10.0.0.2"), ip("10.0.0.3")
	mac := MustParseMAC("02:00:00:00:04:01")
	for _, vtep := range []netip.Addr{a, b, c} {
		if _, err := cp.AddRoute(NewIMETRoute(vtep, 0, 15001)); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := cp.AddRoute(Route{
		Type:   RouteTypeMACIPAdvertisement,
		Origin: a,
		EthTag: 1500,
		MAC:    mac,
		VNI:    15001,
	}); err != nil {
		t.Fatal(err)
	}
	state := cp.CompileVTEP(c)
	bum := state.BUMForVLAN(1500)
	if len(bum) != 2 || !bumHas(bum, a) || !bumHas(bum, b) {
		t.Fatalf("wildcard IMET BUM = %+v", bum)
	}
}

func TestBGPUpdateExtendedLengthAttribute(t *testing.T) {
	nh := ip("10.0.0.1")
	var routes []Route
	for i := 0; i < 20; i++ {
		mac := MAC{0x02, 0, 0, 0, 1, byte(i)}
		r := NewMACRoute(nh, 1600, mac, 16001)
		r.IP = netip.AddrFrom4([4]byte{192, 0, 2, byte(i)})
		routes = append(routes, r)
	}
	msg, err := MarshalBGPUpdate(nh, routes, nil)
	if err != nil {
		t.Fatal(err)
	}
	update, err := ParseBGPUpdate(msg)
	if err != nil {
		t.Fatal(err)
	}
	if len(update.Routes) != len(routes) {
		t.Fatalf("parsed %d routes, want %d", len(update.Routes), len(routes))
	}
}

func TestIPv4MappedPrefixNormalization(t *testing.T) {
	mapped := netip.MustParsePrefix("::ffff:192.0.2.0/120")
	got := PrefixOf(mapped)
	if want := netip.MustParsePrefix("192.0.2.0/24"); got != want {
		t.Fatalf("PrefixOf(%s) = %s, want %s", mapped, got, want)
	}
	r := NewIPPrefixRoute(ip("10.0.0.1"), mapped, ip("192.0.2.1"), 17001)
	wire, err := MarshalNLRI(r)
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseNLRI(wire)
	if err != nil {
		t.Fatal(err)
	}
	if len(parsed) != 1 || parsed[0].Prefix != netip.MustParsePrefix("192.0.2.0/24") {
		t.Fatalf("parsed prefix = %+v", parsed)
	}
}

func TestType3OriginatorSurvivesBGPNextHop(t *testing.T) {
	originator := ip("10.0.0.1")
	nextHop := ip("10.0.0.9")
	r := NewIMETRoute(originator, 1800, 18001)
	msg, err := MarshalBGPUpdate(nextHop, []Route{r}, nil)
	if err != nil {
		t.Fatal(err)
	}
	update, err := ParseBGPUpdate(msg)
	if err != nil {
		t.Fatal(err)
	}
	if len(update.Routes) != 1 {
		t.Fatalf("got %d routes", len(update.Routes))
	}
	if update.Routes[0].Origin != originator {
		t.Fatalf("originator overwritten: %s", update.Routes[0].Origin)
	}
	if update.Routes[0].NextHop != nextHop {
		t.Fatalf("next hop = %s, want %s", update.Routes[0].NextHop, nextHop)
	}
}

func TestSequenceIsMonotonicPerOrigin(t *testing.T) {
	cp := NewControlPlane(Config{MaxMigrations: 10})
	a, b := ip("10.0.0.1"), ip("10.0.0.2")
	mac := MustParseMAC("02:00:00:00:05:01")

	r := NewMACRoute(a, 1900, mac, 19001)
	r.Mobility = NewMACMobility(10, false)
	if _, err := cp.AddRoute(r); err != nil {
		t.Fatal(err)
	}
	r.Mobility = NewMACMobility(5, false)
	if _, err := cp.AddRoute(r); err != nil {
		t.Fatal(err)
	}
	best, ok := cp.BestPath(1900, mac)
	if !ok || best.Mobility.Seq != 10 {
		t.Fatalf("same-origin sequence moved backwards: %+v", best)
	}
	r = NewMACRoute(b, 1900, mac, 19001)
	r.Mobility = NewMACMobility(7, false)
	if _, err := cp.AddRoute(r); err != nil {
		t.Fatal(err)
	}
	best, ok = cp.BestPath(1900, mac)
	if !ok || best.Origin != a || best.Mobility.Seq != 10 {
		t.Fatalf("stale origin should still win: %+v", best)
	}
}

func TestStickyNotClearedBySameOriginReAdvertisement(t *testing.T) {
	cp := NewControlPlane(Config{MaxMigrations: 10})
	a := ip("10.0.0.1")
	mac := MustParseMAC("02:00:00:00:05:02")
	r := NewMACRoute(a, 1901, mac, 19001)
	r.Mobility = NewMACMobility(3, true)
	if _, err := cp.AddRoute(r); err != nil {
		t.Fatal(err)
	}
	r.Mobility = NewMACMobility(20, false)
	if _, err := cp.AddRoute(r); err != nil {
		t.Fatal(err)
	}
	best, ok := cp.BestPath(1901, mac)
	if !ok || !best.Mobility.Sticky || best.Mobility.Seq != 20 {
		t.Fatalf("sticky flag was cleared: %+v", best)
	}
}

func TestBGPUpdateDrivenMassWithdraw(t *testing.T) {
	cp := NewControlPlane()
	a, b := ip("10.0.0.1"), ip("10.0.0.2")
	esi := MustParseESI("beef")
	mac := MustParseMAC("02:00:00:00:06:01")
	ad := NewADRoute(a, esi, 0, 20001)
	macRoute := NewMACRoute(a, 2000, mac, 20001)
	macRoute.ESI = esi

	updateBytes, err := MarshalBGPUpdate(a, []Route{ad, macRoute}, nil)
	if err != nil {
		t.Fatal(err)
	}
	update, err := ParseBGPUpdate(updateBytes)
	if err != nil {
		t.Fatal(err)
	}
	for _, r := range update.Routes {
		if _, err := cp.AddRoute(r); err != nil {
			t.Fatal(err)
		}
	}
	if entry, ok := cp.CompileVTEP(b).LookupMAC(2000, mac); !ok || entry.NextHops[0] != a {
		t.Fatalf("pre-withdraw FDB = %+v", entry)
	}

	withdrawBytes, err := MarshalBGPUpdate(a, nil, []Route{ad})
	if err != nil {
		t.Fatal(err)
	}
	withdraw, err := ParseBGPUpdateFrom(withdrawBytes, a)
	if err != nil {
		t.Fatal(err)
	}
	if len(withdraw.Withdrawals) != 1 {
		t.Fatalf("got %d withdrawals", len(withdraw.Withdrawals))
	}
	res := cp.WithdrawRoute(withdraw.Withdrawals[0])
	if res.MassWithdraw == nil || res.MassWithdraw.Count() != 1 {
		t.Fatalf("mass withdraw = %+v", res.MassWithdraw)
	}
	if _, ok := cp.CompileVTEP(b).LookupMAC(2000, mac); ok {
		t.Fatal("MAC survived wire-driven mass withdraw")
	}
}
