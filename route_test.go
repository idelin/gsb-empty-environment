package ospfv3

import (
	"testing"
)

func TestPrefixAttachmentCostsAndFiltering(t *testing.T) {
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
		P2PLink(10, 1, 2, rid2)))
	addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
		P2PLink(10, 2, 1, rid1)))
	addLSA(t, db, makePrefixes(t, rid1, InitialSequenceNumber, LSATypeRouter, 0, rid1,
		mustPrefix(t, "2001:db8:1::/64", 0, 0)))
	addLSA(t, db, makePrefixes(t, rid2, InitialSequenceNumber, LSATypeRouter, 0, rid2,
		mustPrefix(t, "2001:db8:2::/64", 0, 5),
		mustPrefix(t, "2001:db8:2:1::/64", PrefixOptionLA, 100),
		mustPrefix(t, "2001:db8:2:2::/64", PrefixOptionNU, 1),
		mustPrefix(t, "2001:db8:2:3::/64", PrefixOptionP, 7)))
	addLSA(t, db, makeRouter(t, rid3, InitialSequenceNumber))
	addLSA(t, db, makePrefixes(t, rid3, InitialSequenceNumber, LSATypeRouter, 0, rid3,
		mustPrefix(t, "2001:db8:3::/64", 0, 1)))

	routes, err := ComputeRoutes(db, rid1)
	if err != nil {
		t.Fatal(err)
	}

	local := requireRoute(t, routes, "2001:db8:1::/64")
	if local.Cost != 0 || len(local.NextHops) != 0 {
		t.Fatalf("local route = %+v, want cost 0 and no next hops", local)
	}
	remote := requireRoute(t, routes, "2001:db8:2::/64")
	if remote.Cost != 15 {
		t.Fatalf("remote cost = %d, want 15", remote.Cost)
	}
	if len(remote.NextHops) != 1 || remote.NextHops[0].RouterID != rid2 {
		t.Fatalf("remote next hops = %v", remote.NextHops)
	}
	la := requireRoute(t, routes, "2001:db8:2:1::/64")
	if la.Cost != 10 {
		t.Fatalf("LA prefix cost = %d, want 10 (zero prefix metric)", la.Cost)
	}
	if _, ok := findRoute(routes, "2001:db8:2:2::/64"); ok {
		t.Fatal("NU prefix was installed")
	}
	propagated := requireRoute(t, routes, "2001:db8:2:3::/64")
	if propagated.Cost != 17 || propagated.PrefixOptions&PrefixOptionP == 0 {
		t.Fatalf("P prefix = %+v, want cost 17 and P bit", propagated)
	}
	if _, ok := findRoute(routes, "2001:db8:3::/64"); ok {
		t.Fatal("prefix attached to a disconnected router was installed")
	}
}

func TestPrefixOnTransitNetwork(t *testing.T) {
	const drInterface = uint32(100)
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
		TransitLink(10, 1, drInterface, rid2)))
	addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
		TransitLink(20, drInterface, drInterface, rid2)))
	addLSA(t, db, makeNetwork(t, rid2, drInterface, InitialSequenceNumber, rid1, rid2))
	addLSA(t, db, makePrefixes(t, rid2, InitialSequenceNumber, LSATypeNetwork, drInterface, rid2,
		mustPrefix(t, "2001:db8:100::/64", 0, 3)))

	routes, err := ComputeRoutes(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	route := requireRoute(t, routes, "2001:db8:100::/64")
	if route.Cost != 13 {
		t.Fatalf("network prefix cost = %d, want 13", route.Cost)
	}
	want := NextHop{
		Type:                VertexNetwork,
		RouterID:            rid2,
		InterfaceID:         1,
		NeighborInterfaceID: drInterface,
		LinkType:            LinkTypeTransitNetwork,
	}
	if len(route.NextHops) != 1 || route.NextHops[0] != want {
		t.Fatalf("network prefix next hops = %v, want [%v]", route.NextHops, want)
	}
	if len(route.Sources) != 1 || route.Sources[0] != NetworkVertex(rid2, drInterface) {
		t.Fatalf("network prefix sources = %v", route.Sources)
	}
}

func TestPrefixMultiSourceECMPMerge(t *testing.T) {
	build := func(r3Metric uint16) []Route {
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(10, 1, 2, rid2),
			P2PLink(10, 3, 4, rid3)))
		addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
			P2PLink(10, 2, 1, rid1)))
		addLSA(t, db, makeRouter(t, rid3, InitialSequenceNumber,
			P2PLink(10, 4, 3, rid1)))
		addLSA(t, db, makePrefixes(t, rid2, InitialSequenceNumber, LSATypeRouter, 0, rid2,
			mustPrefix(t, "2001:db8:aa::/64", 0, 5)))
		addLSA(t, db, makePrefixes(t, rid3, InitialSequenceNumber, LSATypeRouter, 0, rid3,
			mustPrefix(t, "2001:db8:aa::/64", 0, r3Metric)))
		routes, err := ComputeRoutes(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		return routes
	}

	t.Run("equal cost merges next hops", func(t *testing.T) {
		route := requireRoute(t, build(5), "2001:db8:aa::/64")
		if route.Cost != 15 {
			t.Fatalf("cost = %d, want 15", route.Cost)
		}
		if len(route.NextHops) != 2 {
			t.Fatalf("next hops = %v, want 2", route.NextHops)
		}
		if len(route.Sources) != 2 {
			t.Fatalf("sources = %v, want 2", route.Sources)
		}
	})

	t.Run("lower cost wins", func(t *testing.T) {
		route := requireRoute(t, build(4), "2001:db8:aa::/64")
		if route.Cost != 14 {
			t.Fatalf("cost = %d, want 14", route.Cost)
		}
		if len(route.NextHops) != 1 || route.NextHops[0].RouterID != rid3 {
			t.Fatalf("next hops = %v, want only R3", route.NextHops)
		}
		if len(route.Sources) != 1 || route.Sources[0] != RouterVertex(rid3) {
			t.Fatalf("sources = %v, want only R3", route.Sources)
		}
	})
}

func TestPrefixDuplicateWithinLSAKeepsMinimum(t *testing.T) {
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
		P2PLink(10, 1, 2, rid2)))
	addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
		P2PLink(10, 2, 1, rid1)))
	addLSA(t, db, makePrefixes(t, rid2, InitialSequenceNumber, LSATypeRouter, 0, rid2,
		mustPrefix(t, "2001:db8:bb::/64", 0, 9),
		mustPrefix(t, "2001:db8:bb::/64", 0, 2)))
	routes, err := ComputeRoutes(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	route := requireRoute(t, routes, "2001:db8:bb::/64")
	if route.Cost != 12 {
		t.Fatalf("cost = %d, want 12", route.Cost)
	}
}

func TestPrefixInvalidReferencesIgnored(t *testing.T) {
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber))
	addLSA(t, db, makePrefixes(t, rid1, InitialSequenceNumber, LSATypeRouter, 0, rid2,
		mustPrefix(t, "2001:db8:cc::/64", 0, 1)))
	addLSA(t, db, makePrefixes(t, rid1, InitialSequenceNumber, LSATypeNetwork, 999, rid3,
		mustPrefix(t, "2001:db8:dd::/64", 0, 1)))
	addLSA(t, db, makePrefixes(t, rid1, InitialSequenceNumber, 0x9999, 1234, rid1,
		mustPrefix(t, "2001:db8:ee::/64", 0, 1)))
	routes, err := ComputeRoutes(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	if len(routes) != 0 {
		t.Fatalf("routes = %v, want none", routes)
	}
}

func TestPrefixRouterReferenceAcceptsRouterID(t *testing.T) {
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber))
	addLSA(t, db, makePrefixes(t, rid1, InitialSequenceNumber, LSATypeRouter, uint32(rid1), rid1,
		mustPrefix(t, "2001:db8:12::/64", 0, 1)))
	routes, err := ComputeRoutes(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	route := requireRoute(t, routes, "2001:db8:12::/64")
	if route.Cost != 1 {
		t.Fatalf("cost = %d, want 1", route.Cost)
	}
}

func TestPrefixMaxAgeIgnored(t *testing.T) {
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber))
	p := makePrefixes(t, rid1, InitialSequenceNumber, LSATypeRouter, 0, rid1,
		mustPrefix(t, "2001:db8:ff::/64", 0, 1))
	addLSA(t, db, p)
	db.SetMaxAge(p.Key())
	routes, err := ComputeRoutes(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	if len(routes) != 0 {
		t.Fatalf("MaxAge prefix produced routes: %v", routes)
	}
}

func TestRoutesSortedByPrefix(t *testing.T) {
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber))
	addLSA(t, db, makePrefixes(t, rid1, InitialSequenceNumber, LSATypeRouter, 0, rid1,
		mustPrefix(t, "2001:db8:20::/64", 0, 0),
		mustPrefix(t, "2001:db8:10::/64", 0, 0),
		mustPrefix(t, "2001:db8::/48", 0, 0)))
	routes, err := ComputeRoutes(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	want := []string{"2001:db8::/48", "2001:db8:10::/64", "2001:db8:20::/64"}
	if len(routes) != len(want) {
		t.Fatalf("got %d routes, want %d", len(routes), len(want))
	}
	for i, prefix := range want {
		if routes[i].Prefix.String() != prefix {
			t.Fatalf("route %d = %s, want %s", i, routes[i].Prefix, prefix)
		}
	}
}
