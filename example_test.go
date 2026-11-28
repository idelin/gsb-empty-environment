package evpn_test

import (
	"fmt"
	"net/netip"

	evpn "prescreen.local/ps-307f190600"
)

func ExampleControlPlane() {
	cp := evpn.NewControlPlane(evpn.Config{MaxMigrations: 10})
	a := netip.MustParseAddr("10.0.0.1")
	b := netip.MustParseAddr("10.0.0.2")
	c := netip.MustParseAddr("10.0.0.3")
	esi := evpn.MustParseESI("100")
	mac := evpn.MustParseMAC("02:00:00:00:00:01")

	cp.AddRoute(evpn.NewADRoute(a, esi, 0, 5001))
	cp.AddRoute(evpn.NewADRoute(b, esi, 0, 5001))
	cp.LearnLocal(evpn.Route{Type: evpn.Type2, Origin: a, EthTag: 100, MAC: mac, ESI: esi, VNI: 5001})
	cp.LearnLocal(evpn.Route{Type: evpn.Type2, Origin: b, EthTag: 100, MAC: mac, ESI: esi, VNI: 5001})

	entry, ok := cp.CompileVTEP(c).LookupMAC(100, mac)
	fmt.Println(ok, entry.ECMP, entry.NextHops)
	// Output: true true [10.0.0.1 10.0.0.2]
}
