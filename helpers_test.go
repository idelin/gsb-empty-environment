package ospfv3

import (
	"net/netip"
	"testing"
)

var (
	rid1 = RouterID(0x01010101)
	rid2 = RouterID(0x02020202)
	rid3 = RouterID(0x03030303)
	rid4 = RouterID(0x04040404)
	rid5 = RouterID(0x05050505)
)

func makeRouter(t *testing.T, adv RouterID, seq uint32, links ...RouterLink) *LSA {
	t.Helper()
	l, err := NewRouterLSA(adv, seq, &RouterLSA{Links: links})
	if err != nil {
		t.Fatalf("NewRouterLSA(%s): %v", adv, err)
	}
	return l
}

func makeNetwork(t *testing.T, dr RouterID, drInterfaceID uint32, seq uint32, attached ...RouterID) *LSA {
	t.Helper()
	l, err := NewNetworkLSA(dr, drInterfaceID, seq, &NetworkLSA{AttachedRouters: attached})
	if err != nil {
		t.Fatalf("NewNetworkLSA(%s,%d): %v", dr, drInterfaceID, err)
	}
	return l
}

func makePrefixes(t *testing.T, adv RouterID, seq uint32, refType uint16, refID uint32, refRouter RouterID, prefixes ...Prefix) *LSA {
	t.Helper()
	l, err := NewIntraAreaPrefixLSA(adv, seq, &IntraAreaPrefixLSA{
		ReferenceType:        refType,
		ReferenceLinkStateID: refID,
		ReferenceRouter:      refRouter,
		Prefixes:             prefixes,
	})
	if err != nil {
		t.Fatalf("NewIntraAreaPrefixLSA(%s): %v", adv, err)
	}
	return l
}

func addLSA(t *testing.T, db *LSDB, l *LSA) {
	t.Helper()
	status, err := db.Insert(l)
	if err != nil {
		t.Fatalf("Insert(%s): %v", l.Key(), err)
	}
	if status == InstallRejected {
		t.Fatalf("Insert(%s) unexpectedly rejected", l.Key())
	}
}

func mustPrefix(t *testing.T, s string, options uint8, metric uint16) Prefix {
	t.Helper()
	p, err := netip.ParsePrefix(s)
	if err != nil {
		t.Fatalf("ParsePrefix(%q): %v", s, err)
	}
	return Prefix{Prefix: p, Options: options, Metric: metric}
}

func findRoute(routes []Route, s string) (Route, bool) {
	p := netip.MustParsePrefix(s)
	for _, route := range routes {
		if route.Prefix == p {
			return route, true
		}
	}
	return Route{}, false
}

func requireRoute(t *testing.T, routes []Route, s string) Route {
	t.Helper()
	route, ok := findRoute(routes, s)
	if !ok {
		var got []string
		for _, r := range routes {
			got = append(got, r.Prefix.String())
		}
		t.Fatalf("route %s not found; got %v", s, got)
	}
	return route
}
