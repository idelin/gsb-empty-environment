package bgp

import (
	"errors"
	"net/netip"
	"testing"
)

func bestPathCandidate(pathID uint32) *Path {
	return &Path{
		Prefix:    netip.MustParsePrefix("10.0.0.0/8"),
		PathID:    pathID,
		PeerIP:    netip.MustParseAddr("192.0.2.1"),
		PeerAS:    65000,
		LocalPref: DefaultLocalPref,
		Origin:    0,
		EBGP:      true,
		IGPMetric: 10,
		RouterID:  netip.MustParseAddr("198.51.100.1"),
	}
}

func TestMEDGroupingIsDeterministicAndOrderIndependent(t *testing.T) {
	// With pairwise MED comparison these paths form a cycle:
	// A beats B on AS-path length, B beats C on MED inside AS65002, and
	// C beats A on AS-path length. Group-wise MED filtering must avoid it.
	a := bestPathCandidate(1)
	a.ASPath = ASPath{seq(65001, 10, 11)}
	a.MED = 50

	b := bestPathCandidate(2)
	b.ASPath = ASPath{seq(65002, 20)}
	b.MED = 100

	c := bestPathCandidate(3)
	c.ASPath = ASPath{seq(65002, 21, 22, 23)}
	c.MED = 10

	paths := []*Path{a, b, c}
	orders := [][3]int{
		{0, 1, 2}, {0, 2, 1}, {1, 0, 2},
		{1, 2, 0}, {2, 0, 1}, {2, 1, 0},
	}
	for _, order := range orders {
		input := []*Path{paths[order[0]], paths[order[1]], paths[order[2]]}
		got, err := SelectBest(input, BestPathOptions{AlwaysCompareMED: false})
		if err != nil {
			t.Fatalf("SelectBest: %v", err)
		}
		if got != a {
			t.Fatalf("order %v selected path %d, want A (1)", order, got.PathID)
		}
	}

	got, err := SelectBest(paths, BestPathOptions{AlwaysCompareMED: true})
	if err != nil {
		t.Fatal(err)
	}
	if got != c {
		t.Fatalf("AlwaysCompareMED selected path %d, want C (3)", got.PathID)
	}
}

func TestBestPathCriteriaOrder(t *testing.T) {
	t.Run("LOCAL_PREF", func(t *testing.T) {
		a := bestPathCandidate(1)
		a.ASPath = ASPath{seq(65001, 1, 2, 3)}
		b := bestPathCandidate(2)
		b.ASPath = ASPath{seq(65001, 9)}
		b.LocalPref = DefaultLocalPref + 1
		assertBest(t, b, a, b)
	})
	t.Run("AS_PATH length with AS_SET and confederations", func(t *testing.T) {
		a := bestPathCandidate(1)
		a.ASPath = ASPath{seq(65001, 1, 2, 3, 4)}
		b := bestPathCandidate(2)
		b.ASPath = ASPath{
			confedSeq(64512, 64513, 64514),
			seq(65001, 1),
			asSet(2, 3, 4, 5),
		}
		assertBest(t, b, a, b)
	})
	t.Run("ORIGIN", func(t *testing.T) {
		a := bestPathCandidate(1)
		a.ASPath = ASPath{seq(65001)}
		a.Origin = 2
		b := bestPathCandidate(2)
		b.ASPath = ASPath{seq(65001)}
		b.Origin = 1
		assertBest(t, b, a, b)
	})
	t.Run("eBGP over iBGP", func(t *testing.T) {
		a := bestPathCandidate(1)
		a.ASPath = ASPath{seq(65001)}
		a.EBGP = false
		b := bestPathCandidate(2)
		b.ASPath = ASPath{seq(65001)}
		assertBest(t, b, a, b)
	})
	t.Run("IGP metric", func(t *testing.T) {
		a := bestPathCandidate(1)
		a.ASPath = ASPath{seq(65001)}
		a.IGPMetric = 100
		b := bestPathCandidate(2)
		b.ASPath = ASPath{seq(65001)}
		b.IGPMetric = 5
		assertBest(t, b, a, b)
	})
	t.Run("CLUSTER_LIST length", func(t *testing.T) {
		a := bestPathCandidate(1)
		a.ASPath = ASPath{seq(65001)}
		a.ClusterList = []netip.Addr{netip.MustParseAddr("192.0.2.10")}
		b := bestPathCandidate(2)
		b.ASPath = ASPath{seq(65001)}
		assertBest(t, b, a, b)
	})
	t.Run("originator ID takes precedence over router ID", func(t *testing.T) {
		a := bestPathCandidate(1)
		a.ASPath = ASPath{seq(65001)}
		a.OriginatorID = netip.MustParseAddr("192.0.2.1")
		a.RouterID = netip.MustParseAddr("198.51.100.9")
		b := bestPathCandidate(2)
		b.ASPath = ASPath{seq(65001)}
		b.RouterID = netip.MustParseAddr("203.0.113.1")
		assertBest(t, a, a, b)
	})
	t.Run("router ID", func(t *testing.T) {
		a := bestPathCandidate(1)
		a.ASPath = ASPath{seq(65001)}
		a.RouterID = netip.MustParseAddr("198.51.100.1")
		b := bestPathCandidate(2)
		b.ASPath = ASPath{seq(65001)}
		b.RouterID = netip.MustParseAddr("203.0.113.1")
		assertBest(t, a, a, b)
	})
	t.Run("peer IP", func(t *testing.T) {
		a := bestPathCandidate(1)
		a.ASPath = ASPath{seq(65001)}
		b := bestPathCandidate(2)
		b.ASPath = ASPath{seq(65001)}
		b.PeerIP = netip.MustParseAddr("192.0.2.2")
		assertBest(t, a, a, b)
	})
	t.Run("PathID stable tie-break", func(t *testing.T) {
		a := bestPathCandidate(5)
		a.ASPath = ASPath{seq(65001)}
		b := bestPathCandidate(3)
		b.ASPath = ASPath{seq(65001)}
		assertBest(t, b, a, b)
	})
}

func assertBest(t *testing.T, want *Path, paths ...*Path) {
	t.Helper()
	got, err := SelectBest(paths, BestPathOptions{AlwaysCompareMED: false})
	if err != nil {
		t.Fatalf("SelectBest: %v", err)
	}
	if got != want {
		t.Fatalf("selected path %d, want %d", got.PathID, want.PathID)
	}
}

func TestBestPathRejectsEmptyAndMixedPrefixes(t *testing.T) {
	if _, err := SelectBest(nil, BestPathOptions{}); !errors.Is(err, ErrNoPaths) {
		t.Fatalf("empty selection error = %v, want ErrNoPaths", err)
	}
	a := bestPathCandidate(1)
	b := bestPathCandidate(2)
	b.Prefix = netip.MustParsePrefix("11.0.0.0/8")
	if _, err := SelectBest([]*Path{a, b}, BestPathOptions{}); !errors.Is(err, ErrPrefixMismatch) {
		t.Fatalf("mixed-prefix error = %v, want ErrPrefixMismatch", err)
	}
}
