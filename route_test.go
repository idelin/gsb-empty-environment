package isis

import (
	"net/netip"
	"testing"
)

func addLSPs(t *testing.T, db *LSDB, lsps ...LSP) {
	t.Helper()
	for _, lsp := range lsps {
		if installed, err := db.Put(lsp); err != nil || !installed {
			t.Fatalf("Put(%s) = %v, %v", lsp.LSPID, installed, err)
		}
	}
}

func findRoute(routes []Route, prefix string) (Route, bool) {
	want := netip.MustParsePrefix(prefix)
	for _, route := range routes {
		if route.Prefix == want {
			return route, true
		}
	}
	return Route{}, false
}

func TestNearestAttachedExitAndExactRoutePreference(t *testing.T) {
	local := MustParseSystemID("0100.0000.0000")
	localID := testLSPID(t, "0100.0000.0000.00-00")
	br1ID := testLSPID(t, "0200.0000.0000.00-00")
	br2ID := testLSPID(t, "0300.0000.0000.00-00")

	l1 := NewLSDB(Level1)
	addLSPs(t, l1,
		sealLSP(t, LSP{
			LSPID:             localID,
			SeqNum:            1,
			RemainingLifetime: DefaultRemainingLifetime,
			Neighbors: []Neighbor{
				{LSPID: br1ID, Metric: 10},
				{LSPID: br2ID, Metric: 20},
			},
		}),
		sealLSP(t, LSP{
			LSPID:             br1ID,
			SeqNum:            1,
			RemainingLifetime: DefaultRemainingLifetime,
			Attached:          true,
			Neighbors:         []Neighbor{{LSPID: localID, Metric: 10}},
			Prefixes: []Prefix{{
				Prefix: netip.MustParsePrefix("192.0.2.0/24"),
				Metric: 7,
			}},
		}),
		sealLSP(t, LSP{
			LSPID:             br2ID,
			SeqNum:            1,
			RemainingLifetime: DefaultRemainingLifetime,
			Attached:          true,
			Neighbors:         []Neighbor{{LSPID: localID, Metric: 20}},
			Prefixes: []Prefix{{
				Prefix: netip.MustParsePrefix("198.51.100.0/24"),
				Metric: 1,
			}},
		}),
	)

	table := ComputeRoutes(local, l1, nil)
	if table.Default == nil {
		t.Fatal("missing ATT default route")
	}
	if table.Default.ExitLSP != br1ID {
		t.Fatalf("default exit = %s, want nearest %s", table.Default.ExitLSP, br1ID)
	}
	if table.Default.Metric != 10 {
		t.Fatalf("default metric = %d, want 10", table.Default.Metric)
	}
	if table.Default.NextHop != br1ID.SystemID {
		t.Fatalf("default next hop = %s, want %s", table.Default.NextHop, br1ID.SystemID)
	}

	// A destination with no matching prefix falls back to the closest ATT
	// router, not the farther one.
	fallback, ok := table.Lookup(netip.MustParseAddr("203.0.113.9"))
	if !ok || !fallback.Default || fallback.ExitLSP != br1ID {
		t.Fatalf("fallback = %#v, %v", fallback, ok)
	}

	// A more specific intra-area route still wins over the default route.
	exact, ok := table.Lookup(netip.MustParseAddr("198.51.100.9"))
	if !ok || exact.Default || exact.ExitLSP != br2ID || exact.Metric != 21 {
		t.Fatalf("specific route = %#v, %v", exact, ok)
	}
	if route, ok := table.LookupPrefix(netip.MustParsePrefix("198.51.100.0/24")); !ok ||
		route.ExitLSP != br2ID {
		t.Fatalf("exact prefix lookup = %#v, %v", route, ok)
	}
}

func TestL1PrefersIntraAreaOverDownLeak(t *testing.T) {
	local := MustParseSystemID("0100.0000.0000")
	localID := testLSPID(t, "0100.0000.0000.00-00")
	intraID := testLSPID(t, "0200.0000.0000.00-00")
	leakID := testLSPID(t, "0300.0000.0000.00-00")

	l1 := NewLSDB(Level1)
	addLSPs(t, l1,
		sealLSP(t, LSP{
			LSPID:             localID,
			SeqNum:            1,
			RemainingLifetime: DefaultRemainingLifetime,
			Neighbors: []Neighbor{
				{LSPID: intraID, Metric: 5},
				{LSPID: leakID, Metric: 5},
			},
		}),
		sealLSP(t, LSP{
			LSPID:             intraID,
			SeqNum:            1,
			RemainingLifetime: DefaultRemainingLifetime,
			Neighbors:         []Neighbor{{LSPID: localID, Metric: 5}},
			Prefixes: []Prefix{{
				Prefix: netip.MustParsePrefix("10.0.0.0/8"),
				Metric: 100,
			}},
		}),
		sealLSP(t, LSP{
			LSPID:             leakID,
			SeqNum:            1,
			RemainingLifetime: DefaultRemainingLifetime,
			Neighbors:         []Neighbor{{LSPID: localID, Metric: 5}},
			Prefixes: []Prefix{{
				Prefix: netip.MustParsePrefix("10.0.0.0/8"),
				Metric: 1,
				UpDown: true,
			}},
		}),
	)

	table := ComputeRoutes(local, l1, nil)
	route, ok := findRoute(table.Level1, "10.0.0.0/8")
	if !ok {
		t.Fatal("missing route")
	}
	if route.UpDown {
		t.Fatalf("L1 selected leaked route despite intra-area route: %#v", route)
	}
	if route.ExitLSP != intraID {
		t.Fatalf("route exit = %s, want %s", route.ExitLSP, intraID)
	}
}

func TestRouteLeakingAndDownBitLoopBarrier(t *testing.T) {
	br1 := MustParseSystemID("0100.0000.0000")
	br1ID := testLSPID(t, "0100.0000.0000.00-00")
	coreID := testLSPID(t, "0900.0000.0000.00-00")

	l2 := NewLSDB(Level2)
	addLSPs(t, l2,
		sealLSP(t, LSP{
			LSPID:             br1ID,
			SeqNum:            1,
			RemainingLifetime: DefaultRemainingLifetime,
			Neighbors:         []Neighbor{{LSPID: coreID, Metric: 5}},
		}),
		sealLSP(t, LSP{
			LSPID:             coreID,
			SeqNum:            1,
			RemainingLifetime: DefaultRemainingLifetime,
			Neighbors:         []Neighbor{{LSPID: br1ID, Metric: 5}},
			Prefixes: []Prefix{{
				Prefix: netip.MustParsePrefix("10.0.0.0/8"),
				Metric: 1,
			}},
		}),
	)
	l2Routes, _ := computeLevelRoutes(br1, l2, Level2)
	leaked := LeakL2ToL1(l2Routes)
	if len(leaked) != 1 || !leaked[0].UpDown || leaked[0].Level != Level1 ||
		leaked[0].SourceLevel != Level2 {
		t.Fatalf("LeakL2ToL1 = %#v", leaked)
	}
	genuine := Route{
		Prefix:      netip.MustParsePrefix("172.16.0.0/12"),
		Metric:      10,
		Level:       Level1,
		SourceLevel: Level1,
	}
	summarized := SummarizeL1ToL2([]Route{genuine, leaked[0]})
	if len(summarized) != 1 || summarized[0].Prefix != genuine.Prefix ||
		summarized[0].UpDown || summarized[0].Level != Level2 {
		t.Fatalf("SummarizeL1ToL2 admitted a Down route: %#v", summarized)
	}

	// BR1 is a real dual-level router: it leaks the L2 prefix into L1 with
	// Down=1 and can summarize its genuine L1 prefix upward.
	l1 := NewLSDB(Level1)
	addLSPs(t, l1, sealLSP(t, LSP{
		LSPID:             br1ID,
		SeqNum:            1,
		RemainingLifetime: DefaultRemainingLifetime,
		Prefixes: []Prefix{{
			Prefix: netip.MustParsePrefix("172.16.0.0/12"),
			Metric: 10,
		}},
	}))
	table := ComputeRoutes(br1, l1, l2)
	downRoute, ok := findRoute(table.Level1, "10.0.0.0/8")
	if !ok || !downRoute.UpDown || downRoute.SourceLevel != Level2 {
		t.Fatalf("BR1 L1 leak = %#v, %v", downRoute, ok)
	}
	if route, ok := findRoute(table.Level2, "10.0.0.0/8"); !ok || route.UpDown {
		t.Fatalf("BR1 L2 native route = %#v, %v", route, ok)
	}
	for _, route := range table.Level2 {
		if route.UpDown {
			t.Fatalf("Down route installed in L2: %#v", route)
		}
	}

	// A second boundary learns BR1's Down-leaked prefix in L1.  Summarizing
	// that L1 RIB into L2 must not put 10/8 back into the backbone.
	br2 := MustParseSystemID("0200.0000.0000")
	br2ID := testLSPID(t, "0200.0000.0000.00-00")
	l1AtBR2 := NewLSDB(Level1)
	addLSPs(t, l1AtBR2,
		sealLSP(t, LSP{
			LSPID:             br2ID,
			SeqNum:            1,
			RemainingLifetime: DefaultRemainingLifetime,
			Neighbors:         []Neighbor{{LSPID: br1ID, Metric: 5}},
			Prefixes: []Prefix{{
				Prefix: netip.MustParsePrefix("192.168.0.0/16"),
				Metric: 1,
			}},
		}),
		sealLSP(t, LSP{
			LSPID:             br1ID,
			SeqNum:            2,
			RemainingLifetime: DefaultRemainingLifetime,
			Neighbors:         []Neighbor{{LSPID: br2ID, Metric: 5}},
			Prefixes: []Prefix{{
				Prefix: netip.MustParsePrefix("10.0.0.0/8"),
				Metric: 1,
				UpDown: true,
			}},
		}),
	)
	l2AtBR2 := NewLSDB(Level2)
	addLSPs(t, l2AtBR2, sealLSP(t, LSP{
		LSPID:             br2ID,
		SeqNum:            2,
		RemainingLifetime: DefaultRemainingLifetime,
	}))
	br2Table := ComputeRoutes(br2, l1AtBR2, l2AtBR2)
	if route, ok := findRoute(br2Table.Level1, "10.0.0.0/8"); !ok || !route.UpDown {
		t.Fatalf("BR2 L1 should carry Down route: %#v, %v", route, ok)
	}
	if route, ok := findRoute(br2Table.Level2, "10.0.0.0/8"); ok {
		t.Fatalf("BR2 re-leaked Down prefix into L2: %#v", route)
	}
	if route, ok := findRoute(br2Table.Level2, "192.168.0.0/16"); !ok || route.UpDown {
		t.Fatalf("BR2 did not summarize genuine L1 route upward: %#v, %v", route, ok)
	}
}
