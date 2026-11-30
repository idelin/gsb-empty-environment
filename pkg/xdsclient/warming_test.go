package xdsclient

import "testing"

// TestListenerWarmingAndAtomicSwitch covers requirement 2: a new listener
// stays warming while its RDS route (and the route's clusters) are missing,
// the old active version keeps serving, repeated updates replace the warming
// slot, and promotion is atomic once all dependencies arrive.
func TestListenerWarmingAndAtomicSwitch(t *testing.T) {
	m := mustManager(t, ModeDelta, SystemClock{})

	// v1 listener with no references activates immediately and serves.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       LDS,
		VersionInfo:   "v1",
		ResponseNonce: "n1",
		Resources:     []*Resource{listener("l", "r1")},
	}); err != nil {
		t.Fatal(err)
	}
	active, _ := m.ActiveResource(LDS, "l")
	if active == nil || active.Version != "r1" {
		t.Fatalf("active listener = %+v, want version r1", active)
	}

	// v2 references route rA which points at cluster c1: both missing.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       LDS,
		VersionInfo:   "v2",
		ResponseNonce: "n2",
		Resources:     []*Resource{listener("l", "r2", "rA")},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, LDS, "l", StateWarming)
	active, _ = m.ActiveResource(LDS, "l")
	if active.Version != "r1" {
		t.Fatalf("old listener must keep serving, got version %q", active.Version)
	}
	warming, _ := m.WarmingResource(LDS, "l")
	if warming == nil || warming.Version != "r2" {
		t.Fatalf("warming listener = %+v, want version r2", warming)
	}

	// Route arrives but its cluster is still missing: still warming.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       RDS,
		VersionInfo:   "rv1",
		ResponseNonce: "rn1",
		Resources:     []*Resource{route("rA", "rr1", "c1")},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, LDS, "l", StateWarming)

	// Another listener update replaces the warming slot (same deps, r3).
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       LDS,
		VersionInfo:   "v3",
		ResponseNonce: "n3",
		Resources:     []*Resource{listener("l", "r3", "rA")},
	}); err != nil {
		t.Fatal(err)
	}
	warming, _ = m.WarmingResource(LDS, "l")
	if warming.Version != "r3" {
		t.Fatalf("warming slot should be replaced, got version %q", warming.Version)
	}

	// Final dependency (the cluster) arrives: r3 promotes atomically.
	req, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "cv1",
		ResponseNonce: "cn1",
		Resources:     []*Resource{staticCluster("c1", "cr1")},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertACK(t, req, "cv1", "cn1")

	assertState(t, m, LDS, "l", StateActive)
	active, _ = m.ActiveResource(LDS, "l")
	if active.Version != "r3" {
		t.Fatalf("promoted listener = %q, want r3", active.Version)
	}
	if w, _ := m.WarmingResource(LDS, "l"); w != nil {
		t.Fatalf("warming slot must be empty after promotion, got %+v", w)
	}
}

// TestClusterWarmingOnEDS covers requirement 2 for the CDS/EDS pair.
func TestClusterWarmingOnEDS(t *testing.T) {
	m := mustManager(t, ModeSotW, SystemClock{})

	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "cv1",
		ResponseNonce: "cn1",
		Resources:     []*Resource{edsCluster("c1", "1", "c1-eds")},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, CDS, "c1", StateWarming)
	if a, _ := m.ActiveResource(CDS, "c1"); a != nil {
		t.Fatal("EDS cluster must not activate before endpoints arrive")
	}

	// Endpoints arrive: cluster promotes atomically.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       EDS,
		VersionInfo:   "ev1",
		ResponseNonce: "en1",
		Resources:     []*Resource{endpoints("c1-eds", "e1")},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, CDS, "c1", StateActive)

	// A new cluster version referencing not-yet-present endpoints warms while
	// the old active cluster keeps serving.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "cv2",
		ResponseNonce: "cn2",
		Resources:     []*Resource{edsCluster("c1", "2", "c1-eds-v2")},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, CDS, "c1", StateWarming)
	active, _ := m.ActiveResource(CDS, "c1")
	if active == nil || active.Version != "1" {
		t.Fatalf("old cluster must keep serving, got %+v", active)
	}

	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       EDS,
		VersionInfo:   "ev2",
		ResponseNonce: "en2",
		Resources:     []*Resource{endpoints("c1-eds-v2", "e2")},
	}); err != nil {
		t.Fatal(err)
	}
	active, _ = m.ActiveResource(CDS, "c1")
	if active.Version != "2" {
		t.Fatalf("promoted cluster = %q, want 2", active.Version)
	}
	assertState(t, m, CDS, "c1", StateActive)

	// A static (non-EDS) cluster has no endpoint dependency and goes active
	// immediately.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "cv3",
		ResponseNonce: "cn3",
		Resources:     []*Resource{staticCluster("c-static", "3")},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, CDS, "c-static", StateActive)
}

// TestMultiDependencyAtomicSwitch makes sure a response that completes several
// dependencies at once promotes everything in a single atomic step.
func TestMultiDependencyAtomicSwitch(t *testing.T) {
	m := mustManager(t, ModeDelta, SystemClock{})

	// Two warming listeners, each waiting on a distinct route+cluster chain.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       LDS,
		VersionInfo:   "lv1",
		ResponseNonce: "ln1",
		Resources: []*Resource{
			listener("l1", "1", "r1"),
			listener("l2", "1", "r2"),
		},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, LDS, "l1", StateWarming)
	assertState(t, m, LDS, "l2", StateWarming)

	// Deliver both routes, both clusters and endpoints in one batch per type.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       RDS,
		VersionInfo:   "rv1",
		ResponseNonce: "rn1",
		Resources: []*Resource{
			route("r1", "1", "c1"),
			route("r2", "1", "c2"),
		},
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "cv1",
		ResponseNonce: "cn1",
		Resources: []*Resource{
			staticCluster("c1", "1"),
			staticCluster("c2", "1"),
		},
	}); err != nil {
		t.Fatal(err)
	}

	assertState(t, m, LDS, "l1", StateActive)
	assertState(t, m, LDS, "l2", StateActive)
	if m.Stats().Promotions < 4 {
		t.Fatalf("expected at least 4 promotions (2 clusters + 2 listeners), got %d", m.Stats().Promotions)
	}
}
