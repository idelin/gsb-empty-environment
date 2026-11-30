package xdsclient

import "testing"

// TestSotWNACKKeepsOldVersionAndActiveState covers requirement 3 for SotW:
// one invalid resource rejects the whole batch, the old active configuration
// is untouched, and the NACK carries the current nonce with the last ACKed
// version_info so the server cannot drift into a re-push loop.
func TestSotWNACKKeepsOldVersionAndActiveState(t *testing.T) {
	m := mustManager(t, ModeSotW, SystemClock{})

	// Establish a good baseline at v1/n1.
	req, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       RDS,
		VersionInfo:   "v1",
		ResponseNonce: "n1",
		Resources:     []*Resource{route("r1", "r1v", "c1")},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertACK(t, req, "v1", "n1")

	// A second full set mixes a valid new route and an invalid one (empty
	// cluster reference). The whole batch must be rejected.
	bad := route("r2", "r2v", "")
	bad.ClusterNames = []string{""}
	req, err = m.HandleResponse(&DiscoveryResponse{
		TypeURL:       RDS,
		VersionInfo:   "v2",
		ResponseNonce: "n2",
		Resources: []*Resource{
			route("r1", "r1v2", "c1"),
			bad,
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertNACK(t, req, "v1", "n2")

	// Last ACKed version stays at v1; nonce advanced to n2.
	if v, _ := m.VersionInfo(RDS); v != "v1" {
		t.Fatalf("last ACKed version = %q, want v1", v)
	}
	if n, _ := m.Nonce(RDS); n != "n2" {
		t.Fatalf("last nonce = %q, want n2", n)
	}

	// Old state preserved: r1 keeps the old version, r2 never landed.
	assertState(t, m, RDS, "r1", StateActive)
	assertState(t, m, RDS, "r2", StateAbsent)
	if a, _ := m.ActiveResource(RDS, "r1"); a.Version != "r1v" {
		t.Fatalf("r1 version = %q, want unchanged r1v", a.Version)
	}

	// A subsequent corrected response at v3 ACKs normally and advances the
	// version, proving the NACK did not corrupt the version stream.
	req, err = m.HandleResponse(&DiscoveryResponse{
		TypeURL:       RDS,
		VersionInfo:   "v3",
		ResponseNonce: "n3",
		Resources:     []*Resource{route("r1", "r1v3", "c1"), route("r2", "r2v3", "c2")},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertACK(t, req, "v3", "n3")
	if v, _ := m.VersionInfo(RDS); v != "v3" {
		t.Fatalf("last ACKed version = %q, want v3", v)
	}
	if m.Stats().NACKs != 1 || m.Stats().ACKs != 2 {
		t.Fatalf("stats = %+v, want 1 NACK and 2 ACKs", m.Stats())
	}
}

// TestDeltaNACKRejectsOnlyInvalidResource covers requirement 3 for Delta:
// valid changes still apply while only the invalid resource is rejected, and
// the NACK still echoes the current nonce with the old version_info.
func TestDeltaNACKRejectsOnlyInvalidResource(t *testing.T) {
	m := mustManager(t, ModeDelta, SystemClock{})

	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       EDS,
		VersionInfo:   "v1",
		ResponseNonce: "n1",
		Resources:     []*Resource{endpoints("e1", "e1v1")},
	}); err != nil {
		t.Fatal(err)
	}

	bad := endpoints("e2", "e2v1")
	bad.Endpoints = []Endpoint{{Address: "", Port: 0}}
	req, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       EDS,
		VersionInfo:   "v2",
		ResponseNonce: "n2",
		Resources: []*Resource{
			endpoints("e1", "e1v2"),
			bad,
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertNACK(t, req, "v1", "n2")

	// e1's valid update applied; e2 was rejected and never landed.
	if a, _ := m.ActiveResource(EDS, "e1"); a.Version != "e1v2" {
		t.Fatalf("valid resource should still apply, got version %q", a.Version)
	}
	assertState(t, m, EDS, "e2", StateAbsent)

	// Delta removal still takes effect alongside a rejected resource.
	req, err = m.HandleResponse(&DiscoveryResponse{
		TypeURL:          EDS,
		VersionInfo:      "v3",
		ResponseNonce:    "n3",
		RemovedResources: []string{"e1"},
		Resources:        []*Resource{bad},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertNACK(t, req, "v1", "n3")
	assertState(t, m, EDS, "e1", StateAbsent)
}

// TestNACKRepeatedResponsesDoNotAdvanceVersion ensures a stream of bad
// responses never moves last ACKed version, preventing a re-push loop.
func TestNACKRepeatedResponsesDoNotAdvanceVersion(t *testing.T) {
	m := mustManager(t, ModeSotW, SystemClock{})

	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "v1",
		ResponseNonce: "n1",
		Resources:     []*Resource{staticCluster("c1", "1")},
	}); err != nil {
		t.Fatal(err)
	}

	for i, nonce := range []string{"n2", "n3", "n4"} {
		bad := staticCluster("", "bad")
		req, err := m.HandleResponse(&DiscoveryResponse{
			TypeURL:       CDS,
			VersionInfo:   "v" + string(rune('2'+i)),
			ResponseNonce: nonce,
			Resources:     []*Resource{bad},
		})
		if err != nil {
			t.Fatal(err)
		}
		assertNACK(t, req, "v1", nonce)
	}
	if v, _ := m.VersionInfo(CDS); v != "v1" {
		t.Fatalf("version drifted to %q after repeated NACKs", v)
	}
	if a, _ := m.ActiveResource(CDS, "c1"); a == nil || a.Version != "1" {
		t.Fatalf("active cluster changed after repeated NACKs: %+v", a)
	}
}
