package rsvpte

import "fmt"

func ExampleEngine() {
	e := NewEngine()
	_ = e.AddLink(Link{ID: "A-B", From: "A", To: "B", Capacity: 100, IGPMetric: 1})
	_ = e.AddLink(Link{ID: "B-C", From: "B", To: "C", Capacity: 100, IGPMetric: 1})

	res, err := e.Setup(SetupRequest{
		ID: "lsp-1", TunnelID: "tunnel-1",
		PathRequest: PathRequest{
			Source: "A", Destination: "C",
			Bandwidth: 40, SetupPriority: Priority3, HoldingPriority: Priority3,
			Metric: MetricIGP,
		},
	})
	if err != nil {
		panic(err)
	}
	fmt.Println(res.Path.Links)

	ledger, _ := e.Ledger("A-B")
	fmt.Println(ledger.UnreservedBandwidth[Priority3])
	// Output:
	// [A-B B-C]
	// 60
}
