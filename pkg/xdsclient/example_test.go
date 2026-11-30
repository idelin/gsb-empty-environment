package xdsclient_test

import (
	"fmt"

	"prescreen.local/ps-53e0c4897a/pkg/xdsclient"
)

// ExampleManager shows the typical SotW lifecycle: subscribe, apply a
// response, observe warming/promotion, and read the ACK/NACK request.
func ExampleManager() {
	mgr, err := xdsclient.NewManager(xdsclient.ModeSotW)
	if err != nil {
		panic(err)
	}
	_ = mgr.Subscribe(xdsclient.CDS, "payment-cluster")

	// A cluster whose EDS endpoints have not arrived yet stays warming.
	req, err := mgr.HandleResponse(&xdsclient.DiscoveryResponse{
		TypeURL:       xdsclient.CDS,
		VersionInfo:   "cds-v1",
		ResponseNonce: "nonce-1",
		Resources: []*xdsclient.Resource{
			{Name: "payment-cluster", Type: xdsclient.CDS, EDSClusterName: "payment-eds"},
		},
	})
	if err != nil {
		panic(err)
	}
	fmt.Printf("first response: nack=%v version=%q nonce=%q\n",
		req.IsNACK(), req.VersionInfo, req.ResponseNonce)

	state, _ := mgr.ResourceState(xdsclient.CDS, "payment-cluster")
	fmt.Println("cluster state before EDS:", state)

	// Endpoints arrive: the cluster promotes to Active atomically.
	_, _ = mgr.HandleResponse(&xdsclient.DiscoveryResponse{
		TypeURL:       xdsclient.EDS,
		VersionInfo:   "eds-v1",
		ResponseNonce: "nonce-2",
		Resources: []*xdsclient.Resource{{
			Name:      "payment-eds",
			Type:      xdsclient.EDS,
			Endpoints: []xdsclient.Endpoint{{Address: "10.0.0.8", Port: 8443}},
		}},
	})
	state, _ = mgr.ResourceState(xdsclient.CDS, "payment-cluster")
	fmt.Println("cluster state after EDS:", state)

	// Output:
	// first response: nack=false version="cds-v1" nonce="nonce-1"
	// cluster state before EDS: Warming
	// cluster state after EDS: Active
}
