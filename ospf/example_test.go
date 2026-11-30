package ospf_test

import (
	"fmt"

	"prescreen.local/ps-6f866f377b/ospf"
)

func Example() {
	topo := ospf.NewTopology()
	db := topo.AddArea(0, false).Database()
	local := ospf.RouterID(ospf.MustIPv4("1.1.1.1"))

	r1 := ospf.NewLSA(ospf.RouterLSA, uint32(local), local, ospf.MinLSSequence)
	r1.Router.Links = []ospf.RouterLink{
		{
			Type:     ospf.LinkPointToPoint,
			LinkID:   uint32(ospf.MustIPv4("2.2.2.2")),
			LinkData: uint32(ospf.MustIPv4("192.168.12.1")),
			Metric:   10,
		},
	}

	neighbor := ospf.RouterID(ospf.MustIPv4("2.2.2.2"))
	r2 := ospf.NewLSA(ospf.RouterLSA, uint32(neighbor), neighbor, ospf.MinLSSequence)
	r2.Router.Links = []ospf.RouterLink{
		{
			Type:     ospf.LinkPointToPoint,
			LinkID:   uint32(local),
			LinkData: uint32(ospf.MustIPv4("192.168.12.2")),
			Metric:   10,
		},
		{
			Type:     ospf.LinkStub,
			LinkID:   uint32(ospf.MustIPv4("10.2.0.0")),
			LinkData: uint32(ospf.MustIPv4("255.255.255.0")),
			Metric:   5,
		},
	}

	db.Receive(r1)
	db.Receive(r2)

	rib := ospf.ComputeRIB(topo, local)
	route := rib.Lookup(ospf.MustIPv4("10.2.0.50"))
	fmt.Printf("origin=%s cost=%d nextHop=%s\n",
		route.Origin, route.Cost, route.NextHops[0])

	db.Advance(ospf.MaxAge)
	flushed := db.IsWithdrawn(r2.Key())
	afterAging := ospf.ComputeRIB(topo, local)
	fmt.Printf("neighbor withdrawn=%v reachable=%v\n",
		flushed, afterAging.Lookup(ospf.MustIPv4("10.2.0.50")) != nil)

	// Output:
	// origin=intra-area cost=15 nextHop=192.168.12.2
	// neighbor withdrawn=true reachable=false
}
