package ospfv3

import (
	"errors"
	"testing"
)

func TestSPFSimpleChainAndDisconnectedRouter(t *testing.T) {
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
		P2PLink(10, 1, 2, rid2)))
	addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
		P2PLink(10, 2, 1, rid1),
		P2PLink(5, 3, 4, rid3)))
	addLSA(t, db, makeRouter(t, rid3, InitialSequenceNumber,
		P2PLink(5, 4, 3, rid2)))
	addLSA(t, db, makeRouter(t, rid4, InitialSequenceNumber))

	tree, err := ComputeSPF(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	if tree.Len() != 3 {
		t.Fatalf("tree has %d vertices, want 3", tree.Len())
	}
	want := map[RouterID]uint32{
		rid1: 0,
		rid2: 10,
		rid3: 15,
	}
	for rid, dist := range want {
		v, ok := tree.RouterVertex(rid)
		if !ok {
			t.Fatalf("router %s missing from tree", rid)
		}
		if v.Distance != dist {
			t.Fatalf("distance to %s = %d, want %d", rid, v.Distance, dist)
		}
	}
	if tree.Reachable(RouterVertex(rid4)) {
		t.Fatal("disconnected router is in the SPF tree")
	}

	root, _ := tree.RouterVertex(rid1)
	if len(root.NextHops) != 0 {
		t.Fatalf("root next hops = %v", root.NextHops)
	}
	r3, _ := tree.RouterVertex(rid3)
	wantHop := NextHop{
		Type:                VertexRouter,
		RouterID:            rid2,
		InterfaceID:         1,
		NeighborInterfaceID: 2,
		LinkType:            LinkTypePointToPoint,
	}
	if len(r3.NextHops) != 1 || r3.NextHops[0] != wantHop {
		t.Fatalf("R3 next hops = %v, want [%v]", r3.NextHops, wantHop)
	}
}

func TestSPFOneWayLinksIgnored(t *testing.T) {
	t.Run("missing reverse link", func(t *testing.T) {
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(10, 1, 2, rid2)))
		addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber))
		tree, err := ComputeSPF(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		if tree.Reachable(RouterVertex(rid2)) {
			t.Fatal("one-way residual link was accepted")
		}
		if tree.Len() != 1 {
			t.Fatalf("tree has %d vertices, want 1", tree.Len())
		}
	})

	t.Run("interface IDs do not match", func(t *testing.T) {
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(10, 1, 2, rid2)))
		addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
			P2PLink(10, 3, 4, rid1)))
		tree, err := ComputeSPF(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		if tree.Reachable(RouterVertex(rid2)) {
			t.Fatal("link with mismatched interface IDs was accepted")
		}
	})

	t.Run("reverse link points at another router", func(t *testing.T) {
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(10, 1, 2, rid2)))
		addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
			P2PLink(10, 2, 1, rid3)))
		tree, err := ComputeSPF(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		if tree.Reachable(RouterVertex(rid2)) {
			t.Fatal("link whose reverse points elsewhere was accepted")
		}
	})

	t.Run("zero interface IDs fall back to router ID", func(t *testing.T) {
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(10, 0, 0, rid2)))
		addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
			P2PLink(10, 0, 0, rid1)))
		tree, err := ComputeSPF(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		if !tree.Reachable(RouterVertex(rid2)) {
			t.Fatal("zero-interface-ID reverse link was not accepted")
		}
	})
}

func TestSPFParallelPointToPointECMP(t *testing.T) {
	t.Run("equal cost links", func(t *testing.T) {
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(10, 1, 2, rid2),
			P2PLink(10, 3, 4, rid2)))
		addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
			P2PLink(10, 2, 1, rid1),
			P2PLink(10, 4, 3, rid1)))
		tree, err := ComputeSPF(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		v, ok := tree.RouterVertex(rid2)
		if !ok || v.Distance != 10 {
			t.Fatalf("R2 vertex = %+v ok=%v", v, ok)
		}
		if len(v.NextHops) != 2 {
			t.Fatalf("next hops = %v, want 2", v.NextHops)
		}
		want := map[NextHop]bool{
			{Type: VertexRouter, RouterID: rid2, InterfaceID: 1, NeighborInterfaceID: 2, LinkType: LinkTypePointToPoint}: true,
			{Type: VertexRouter, RouterID: rid2, InterfaceID: 3, NeighborInterfaceID: 4, LinkType: LinkTypePointToPoint}: true,
		}
		for _, hop := range v.NextHops {
			if !want[hop] {
				t.Fatalf("unexpected next hop %+v", hop)
			}
		}
	})

	t.Run("unequal cost links keep only the best", func(t *testing.T) {
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(5, 1, 2, rid2),
			P2PLink(10, 3, 4, rid2)))
		addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
			P2PLink(5, 2, 1, rid1),
			P2PLink(10, 4, 3, rid1)))
		tree, err := ComputeSPF(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		v, _ := tree.RouterVertex(rid2)
		if v.Distance != 5 {
			t.Fatalf("distance = %d, want 5", v.Distance)
		}
		if len(v.NextHops) != 1 || v.NextHops[0].InterfaceID != 1 {
			t.Fatalf("next hops = %v, want only local interface 1", v.NextHops)
		}
	})

	t.Run("one unmatched parallel link is ignored", func(t *testing.T) {
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(10, 1, 2, rid2),
			P2PLink(10, 3, 4, rid2)))
		addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
			P2PLink(10, 2, 1, rid1)))
		tree, err := ComputeSPF(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		v, _ := tree.RouterVertex(rid2)
		if v.Distance != 10 {
			t.Fatalf("distance = %d, want 10", v.Distance)
		}
		if len(v.NextHops) != 1 {
			t.Fatalf("next hops = %v, want one matched link", v.NextHops)
		}
	})
}

func TestSPFTransitNetwork(t *testing.T) {
	const drInterface = uint32(100)
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
		TransitLink(10, 1, drInterface, rid2)))
	addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
		TransitLink(20, drInterface, drInterface, rid2),
		P2PLink(5, 101, 102, rid3)))
	addLSA(t, db, makeRouter(t, rid3, InitialSequenceNumber,
		P2PLink(5, 102, 101, rid2)))
	addLSA(t, db, makeNetwork(t, rid2, drInterface, InitialSequenceNumber, rid1, rid2))

	tree, err := ComputeSPF(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	netID := NetworkVertex(rid2, drInterface)
	if dist, ok := tree.Distance(netID); !ok || dist != 10 {
		t.Fatalf("network distance = %d ok=%v, want 10", dist, ok)
	}
	if dist, ok := tree.Distance(RouterVertex(rid2)); !ok || dist != 10 {
		t.Fatalf("R2 distance = %d ok=%v, want 10", dist, ok)
	}
	if dist, ok := tree.Distance(RouterVertex(rid3)); !ok || dist != 15 {
		t.Fatalf("R3 distance = %d ok=%v, want 15", dist, ok)
	}
	wantHop := NextHop{
		Type:                VertexNetwork,
		RouterID:            rid2,
		InterfaceID:         1,
		NeighborInterfaceID: drInterface,
		LinkType:            LinkTypeTransitNetwork,
	}
	for _, rid := range []RouterID{rid2, rid3} {
		v, _ := tree.RouterVertex(rid)
		if len(v.NextHops) != 1 || v.NextHops[0] != wantHop {
			t.Fatalf("%s next hops = %v, want [%v]", rid, v.NextHops, wantHop)
		}
	}
}

func TestSPFNetworkAttachedRouterWithoutTransitLinkExcluded(t *testing.T) {
	const drInterface = uint32(100)
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
		TransitLink(10, 1, drInterface, rid1)))
	addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber))
	addLSA(t, db, makeNetwork(t, rid1, drInterface, InitialSequenceNumber, rid1, rid2))

	tree, err := ComputeSPF(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	if !tree.Reachable(NetworkVertex(rid1, drInterface)) {
		t.Fatal("network vertex missing")
	}
	if tree.Reachable(RouterVertex(rid2)) {
		t.Fatal("attached router without a transit link was accepted")
	}
}

func TestSPFTransitNetworkECMP(t *testing.T) {
	const (
		dr2Interface = uint32(100)
		dr3Interface = uint32(200)
	)
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
		TransitLink(10, 1, dr2Interface, rid2),
		TransitLink(10, 2, dr3Interface, rid3)))
	addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
		TransitLink(10, dr2Interface, dr2Interface, rid2)))
	addLSA(t, db, makeRouter(t, rid3, InitialSequenceNumber,
		TransitLink(10, dr3Interface, dr3Interface, rid3)))
	addLSA(t, db, makeRouter(t, rid4, InitialSequenceNumber,
		TransitLink(10, 4, dr2Interface, rid2),
		TransitLink(10, 5, dr3Interface, rid3)))
	addLSA(t, db, makeNetwork(t, rid2, dr2Interface, InitialSequenceNumber, rid1, rid2, rid4))
	addLSA(t, db, makeNetwork(t, rid3, dr3Interface, InitialSequenceNumber, rid1, rid3, rid4))

	tree, err := ComputeSPF(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	v, ok := tree.RouterVertex(rid4)
	if !ok || v.Distance != 10 {
		t.Fatalf("R4 vertex = %+v ok=%v, want distance 10", v, ok)
	}
	if len(v.NextHops) != 2 {
		t.Fatalf("R4 next hops = %v, want two transit networks", v.NextHops)
	}
	want := map[NextHop]bool{
		{Type: VertexNetwork, RouterID: rid2, InterfaceID: 1, NeighborInterfaceID: dr2Interface, LinkType: LinkTypeTransitNetwork}: true,
		{Type: VertexNetwork, RouterID: rid3, InterfaceID: 2, NeighborInterfaceID: dr3Interface, LinkType: LinkTypeTransitNetwork}: true,
	}
	for _, hop := range v.NextHops {
		if !want[hop] {
			t.Fatalf("unexpected next hop %+v", hop)
		}
	}
}

func TestSPFVirtualLink(t *testing.T) {
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
		VirtualLink(7, 1, 2, rid2)))
	addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
		VirtualLink(7, 2, 1, rid1)))
	tree, err := ComputeSPF(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	v, ok := tree.RouterVertex(rid2)
	if !ok || v.Distance != 7 {
		t.Fatalf("virtual link vertex = %+v ok=%v", v, ok)
	}
	if len(v.NextHops) != 1 || v.NextHops[0].LinkType != LinkTypeVirtualLink {
		t.Fatalf("virtual next hop = %v", v.NextHops)
	}
}

func TestSPFRouterLSAFragmentAggregation(t *testing.T) {
	db := NewLSDB()
	addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
		P2PLink(10, 1, 2, rid2)))

	r2First, err := NewRouterLSAFragment(rid2, 0, InitialSequenceNumber, &RouterLSA{
		Links: []RouterLink{P2PLink(10, 2, 1, rid1)},
	})
	if err != nil {
		t.Fatal(err)
	}
	r2Second, err := NewRouterLSAFragment(rid2, 17, InitialSequenceNumber, &RouterLSA{
		Links: []RouterLink{P2PLink(5, 3, 4, rid3)},
	})
	if err != nil {
		t.Fatal(err)
	}
	addLSA(t, db, r2First)
	addLSA(t, db, r2Second)
	addLSA(t, db, makeRouter(t, rid3, InitialSequenceNumber,
		P2PLink(5, 4, 3, rid2)))

	tree, err := ComputeSPF(db, rid1)
	if err != nil {
		t.Fatal(err)
	}
	if dist, ok := tree.Distance(RouterVertex(rid2)); !ok || dist != 10 {
		t.Fatalf("R2 distance = %d ok=%v, want 10", dist, ok)
	}
	if dist, ok := tree.Distance(RouterVertex(rid3)); !ok || dist != 15 {
		t.Fatalf("R3 distance = %d ok=%v, want 15", dist, ok)
	}
}

func TestSPFMaxAgeExclusion(t *testing.T) {
	t.Run("remote router flushed", func(t *testing.T) {
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(10, 1, 2, rid2)))
		r2 := makeRouter(t, rid2, InitialSequenceNumber,
			P2PLink(10, 2, 1, rid1))
		addLSA(t, db, r2)
		if !db.SetMaxAge(r2.Key()) {
			t.Fatal("SetMaxAge failed")
		}
		tree, err := ComputeSPF(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		if tree.Reachable(RouterVertex(rid2)) {
			t.Fatal("MaxAge Router-LSA was used by SPF")
		}
	})

	t.Run("root flushed", func(t *testing.T) {
		db := NewLSDB()
		r1 := makeRouter(t, rid1, InitialSequenceNumber)
		addLSA(t, db, r1)
		db.SetMaxAge(r1.Key())
		if _, err := ComputeSPF(db, rid1); !errors.Is(err, ErrRootLSA) {
			t.Fatalf("error = %v, want ErrRootLSA", err)
		}
	})

	t.Run("network flushed", func(t *testing.T) {
		const drInterface = uint32(100)
		db := NewLSDB()
		addLSA(t, db, makeRouter(t, rid1, InitialSequenceNumber,
			TransitLink(10, 1, drInterface, rid2)))
		addLSA(t, db, makeRouter(t, rid2, InitialSequenceNumber,
			TransitLink(10, drInterface, drInterface, rid2)))
		n := makeNetwork(t, rid2, drInterface, InitialSequenceNumber, rid1, rid2)
		addLSA(t, db, n)
		db.SetMaxAge(n.Key())
		tree, err := ComputeSPF(db, rid1)
		if err != nil {
			t.Fatal(err)
		}
		if tree.Reachable(NetworkVertex(rid2, drInterface)) {
			t.Fatal("MaxAge Network-LSA was used by SPF")
		}
		if tree.Reachable(RouterVertex(rid2)) {
			t.Fatal("router behind a flushed network is reachable")
		}
	})
}

func TestSPFRootMissing(t *testing.T) {
	if _, err := ComputeSPF(NewLSDB(), rid1); !errors.Is(err, ErrRootLSA) {
		t.Fatalf("error = %v, want ErrRootLSA", err)
	}
	if _, err := ComputeSPF(nil, rid1); !errors.Is(err, ErrNilLSDB) {
		t.Fatalf("nil LSDB error = %v", err)
	}
}
