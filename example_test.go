package ospfv3_test

import (
	"fmt"
	"net/netip"

	ospfv3 "prescreen.local/ps-91fa9729bc"
)

func ExampleComputeRoutes() {
	const (
		r1 = ospfv3.RouterID(0x01010101)
		r2 = ospfv3.RouterID(0x02020202)
	)
	db := ospfv3.NewLSDB()

	router1, err := ospfv3.NewRouterLSA(r1, ospfv3.InitialSequenceNumber, &ospfv3.RouterLSA{
		Links: []ospfv3.RouterLink{ospfv3.P2PLink(10, 1, 2, r2)},
	})
	if err != nil {
		panic(err)
	}
	router2, err := ospfv3.NewRouterLSA(r2, ospfv3.InitialSequenceNumber, &ospfv3.RouterLSA{
		Links: []ospfv3.RouterLink{ospfv3.P2PLink(10, 2, 1, r1)},
	})
	if err != nil {
		panic(err)
	}
	prefixes, err := ospfv3.NewIntraAreaPrefixLSA(r2, ospfv3.InitialSequenceNumber, &ospfv3.IntraAreaPrefixLSA{
		ReferenceType:        ospfv3.LSATypeRouter,
		ReferenceLinkStateID: 0,
		ReferenceRouter:      r2,
		Prefixes: []ospfv3.Prefix{{
			Prefix: netip.MustParsePrefix("2001:db8:2::/64"),
			Metric: 0,
		}},
	})
	if err != nil {
		panic(err)
	}
	for _, lsa := range []*ospfv3.LSA{router1, router2, prefixes} {
		if _, err := db.Insert(lsa); err != nil {
			panic(err)
		}
	}

	routes, err := ospfv3.ComputeRoutes(db, r1)
	if err != nil {
		panic(err)
	}
	for _, route := range routes {
		fmt.Printf("%s cost=%d hops=%d\n", route.Prefix, route.Cost, len(route.NextHops))
	}
	// Output:
	// 2001:db8:2::/64 cost=10 hops=1
}
