package xdsclient

import "testing"

// TestNewManagerRejectsBadMode guards construction-time validation.
func TestNewManagerRejectsBadMode(t *testing.T) {
	if _, err := NewManager(ModeUnspecified); err == nil {
		t.Fatal("NewManager must reject unspecified mode")
	}
}

// TestUnknownResourceTypeErrors ensures every public entry point validates the
// resource type instead of silently creating a new store.
func TestUnknownResourceTypeErrors(t *testing.T) {
	m := mustManager(t, ModeSotW, SystemClock{})
	badType := ResourceType("type.googleapis.com/Unknown")

	if err := m.Subscribe(badType, "x"); err == nil {
		t.Fatal("Subscribe should reject unknown type")
	}
	if err := m.SetWildcard(badType, true); err == nil {
		t.Fatal("SetWildcard should reject unknown type")
	}
	if _, _, err := m.SubscriptionState(badType); err == nil {
		t.Fatal("SubscriptionState should reject unknown type")
	}
	if _, err := m.VersionInfo(badType); err == nil {
		t.Fatal("VersionInfo should reject unknown type")
	}
	if _, err := m.Nonce(badType); err == nil {
		t.Fatal("Nonce should reject unknown type")
	}
	if _, err := m.ActiveResource(badType, "x"); err == nil {
		t.Fatal("ActiveResource should reject unknown type")
	}
	if _, err := m.WarmingResource(badType, "x"); err == nil {
		t.Fatal("WarmingResource should reject unknown type")
	}
	if _, err := m.ResourceState(badType, "x"); err == nil {
		t.Fatal("ResourceState should reject unknown type")
	}
	if _, err := m.ActiveResources(badType); err == nil {
		t.Fatal("ActiveResources should reject unknown type")
	}
	if _, err := m.InitialResourceVersions(badType); err == nil {
		t.Fatal("InitialResourceVersions should reject unknown type")
	}
	if _, err := m.OpenStreamRequest(badType); err == nil {
		t.Fatal("OpenStreamRequest should reject unknown type")
	}
	if _, err := m.HandleResponse(&DiscoveryResponse{TypeURL: badType, ResponseNonce: "n"}); err == nil {
		t.Fatal("HandleResponse should reject unknown type")
	}
	if err := m.Unsubscribe(badType, "x"); err == nil {
		t.Fatal("Unsubscribe should reject unknown type")
	}
}

// TestModeMismatchRejected ensures a Delta-flavored response cannot be fed to
// a SotW manager (and vice versa).
func TestModeMismatchRejected(t *testing.T) {
	m := mustManager(t, ModeSotW, SystemClock{})
	_, err := m.HandleResponse(&DiscoveryResponse{
		Mode:          ModeDelta,
		TypeURL:       LDS,
		ResponseNonce: "n1",
	})
	if err == nil {
		t.Fatal("mode mismatch must return an error before any state change")
	}
}

// TestDependencyRemovalCascadesToWarming checks the transitive side of the
// warming state machine: deleting an EDS resource demotes the cluster and the
// listener that (through its route) depends on it, all within one response.
func TestDependencyRemovalCascadesToWarming(t *testing.T) {
	m := mustManager(t, ModeDelta, SystemClock{})

	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       EDS,
		VersionInfo:   "e",
		ResponseNonce: "en",
		Resources:     []*Resource{endpoints("c1-eds", "1")},
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "c",
		ResponseNonce: "cn",
		Resources:     []*Resource{edsCluster("c1", "1", "c1-eds")},
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       RDS,
		VersionInfo:   "r",
		ResponseNonce: "rn",
		Resources:     []*Resource{route("r1", "1", "c1")},
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       LDS,
		VersionInfo:   "l",
		ResponseNonce: "ln",
		Resources:     []*Resource{listener("l1", "1", "r1")},
	}); err != nil {
		t.Fatal(err)
	}

	assertState(t, m, LDS, "l1", StateActive)
	assertState(t, m, CDS, "c1", StateActive)

	// Remove the endpoints explicitly (Delta): cluster and listener demote.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:          EDS,
		VersionInfo:      "e2",
		ResponseNonce:    "en2",
		RemovedResources: []string{"c1-eds"},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, CDS, "c1", StateWarming)
	assertState(t, m, LDS, "l1", StateWarming)

	// Re-delivering endpoints re-promotes the whole chain atomically.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       EDS,
		VersionInfo:   "e3",
		ResponseNonce: "en3",
		Resources:     []*Resource{endpoints("c1-eds", "2")},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, CDS, "c1", StateActive)
	assertState(t, m, LDS, "l1", StateActive)
}
