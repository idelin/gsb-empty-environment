package xdsclient

import "testing"

// TestDeltaReconnectInitialResourceVersions covers requirement 4: the first
// request on a reconnected Delta stream reports every held resource version so
// the server only sends the diff plus deletions.
func TestDeltaReconnectInitialResourceVersions(t *testing.T) {
	m := mustManager(t, ModeDelta, SystemClock{})

	// One active listener, one warming cluster (EDS missing).
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       LDS,
		VersionInfo:   "lv1",
		ResponseNonce: "ln1",
		Resources:     []*Resource{listener("l1", "l1v2")},
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "cv1",
		ResponseNonce: "cn1",
		Resources:     []*Resource{edsCluster("c1", "c1v3", "c1-eds")},
	}); err != nil {
		t.Fatal(err)
	}

	req, err := m.OpenStreamRequest(CDS)
	if err != nil {
		t.Fatal(err)
	}
	if req.Mode != ModeDelta {
		t.Fatalf("request mode = %v, want DELTA", req.Mode)
	}
	if req.VersionInfo != "cv1" {
		t.Fatalf("reconnect version_info = %q, want cv1", req.VersionInfo)
	}
	if req.ResponseNonce != "" {
		t.Fatalf("reconnect request must start with empty nonce, got %q", req.ResponseNonce)
	}
	want := map[string]string{"c1": "c1v3"}
	if len(req.InitialResourceVersions) != len(want) || req.InitialResourceVersions["c1"] != "c1v3" {
		t.Fatalf("initial_resource_versions = %+v, want %+v (incl. warming resources)", req.InitialResourceVersions, want)
	}

	// LDS stream reports its own map and the wildcard flag.
	if err := m.SetWildcard(LDS, true); err != nil {
		t.Fatal(err)
	}
	req, err = m.OpenStreamRequest(LDS)
	if err != nil {
		t.Fatal(err)
	}
	if !req.Wildcard || req.Names != nil {
		t.Fatalf("wildcard reconnect request = %+v", req)
	}
	if req.InitialResourceVersions["l1"] != "l1v2" {
		t.Fatalf("LDS initial_resource_versions = %+v", req.InitialResourceVersions)
	}
}

// TestSotWReconnectCarriesNamesAndNoResourceVersions ensures SotW reconnects
// use resource_names and never populate the Delta-only version map.
func TestSotWReconnectCarriesNamesAndNoResourceVersions(t *testing.T) {
	m := mustManager(t, ModeSotW, SystemClock{})
	if err := m.Subscribe(RDS, "r1", "r2"); err != nil {
		t.Fatal(err)
	}
	req, err := m.OpenStreamRequest(RDS)
	if err != nil {
		t.Fatal(err)
	}
	if req.Mode != ModeSotW || req.Wildcard {
		t.Fatalf("unexpected request: %+v", req)
	}
	if len(req.Names) != 2 {
		t.Fatalf("resource_names = %v, want 2 explicit names", req.Names)
	}
	if req.InitialResourceVersions != nil {
		t.Fatalf("SotW must not send initial_resource_versions, got %+v", req.InitialResourceVersions)
	}
}

// TestSubscriptionStateTracking verifies explicit set + wildcard bookkeeping.
func TestSubscriptionStateTracking(t *testing.T) {
	m := mustManager(t, ModeDelta, SystemClock{})
	if err := m.Subscribe(CDS, "c1", "c1", "c2"); err != nil {
		t.Fatal(err)
	}
	wildcard, names, err := m.SubscriptionState(CDS)
	if err != nil {
		t.Fatal(err)
	}
	if wildcard || len(names) != 2 || names[0] != "c1" || names[1] != "c2" {
		t.Fatalf("subscription state = (%v, %v)", wildcard, names)
	}

	if err := m.Subscribe(CDS, Wildcard); err != nil {
		t.Fatal(err)
	}
	wildcard, _, _ = m.SubscriptionState(CDS)
	if !wildcard {
		t.Fatal("wildcard flag not recorded")
	}

	if err := m.Unsubscribe(CDS, Wildcard); err != nil {
		t.Fatal(err)
	}
	wildcard, _, _ = m.SubscriptionState(CDS)
	if wildcard {
		t.Fatal("wildcard flag should clear")
	}
}
