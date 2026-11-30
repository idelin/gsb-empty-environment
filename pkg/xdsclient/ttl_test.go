package xdsclient

import (
	"testing"
	"time"
)

// TestTTLExpiryEvictsAndHeartbeatRefreshes covers requirement 1 TTL behavior:
// expired resources are evicted automatically, and a same-version heartbeat
// only refreshes the timer without re-running validation.
func TestTTLExpiryEvictsAndHeartbeatRefreshes(t *testing.T) {
	base := time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	clock := NewFakeClock(base)
	m := mustManager(t, ModeDelta, clock)

	r := route("r1", "r1v", "c1")
	r.TTL = 5 * time.Second
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       RDS,
		VersionInfo:   "v1",
		ResponseNonce: "n1",
		Resources:     []*Resource{r},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, RDS, "r1", StateActive)

	// Advance 4s (still alive), then deliver a same-version heartbeat and
	// advance another 4s: without the TTL refresh the resource would be gone.
	clock.Advance(4 * time.Second)
	assertState(t, m, RDS, "r1", StateActive)

	heartbeat := route("r1", "r1v", "c1")
	heartbeat.TTL = 5 * time.Second
	before := m.Stats()
	req, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       RDS,
		VersionInfo:   "v1",
		ResponseNonce: "n1-hb",
		Resources:     []*Resource{heartbeat},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertACK(t, req, "v1", "n1-hb")
	if got := m.Stats().Heartbeats; got != before.Heartbeats+1 {
		t.Fatalf("heartbeats = %d, want %d", got, before.Heartbeats+1)
	}

	clock.Advance(4 * time.Second)
	assertState(t, m, RDS, "r1", StateActive)

	// No further heartbeat: the refreshed TTL now expires at t=13s.
	clock.Advance(2 * time.Second)
	assertState(t, m, RDS, "r1", StateAbsent)
	if got := m.Stats().TTLEvictions; got != 1 {
		t.Fatalf("TTL evictions = %d, want 1", got)
	}
}

// TestTTLExpiryDemotesDependentCluster checks that evicting an EDS resource
// demotes the dependent active cluster back to warming instead of leaving a
// broken active configuration, and that a new EDS delivery promotes it again.
func TestTTLExpiryDemotesDependentCluster(t *testing.T) {
	base := time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	clock := NewFakeClock(base)
	m := mustManager(t, ModeDelta, clock)

	eds := endpoints("c1-eds", "e1")
	eds.TTL = 3 * time.Second
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       EDS,
		VersionInfo:   "ev1",
		ResponseNonce: "en1",
		Resources:     []*Resource{eds},
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "cv1",
		ResponseNonce: "cn1",
		Resources:     []*Resource{edsCluster("c1", "1", "c1-eds")},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, CDS, "c1", StateActive)

	clock.Advance(3 * time.Second)
	assertState(t, m, EDS, "c1-eds", StateAbsent)
	assertState(t, m, CDS, "c1", StateWarming)

	// Fresh endpoints bring the cluster back.
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       EDS,
		VersionInfo:   "ev2",
		ResponseNonce: "en2",
		Resources:     []*Resource{endpoints("c1-eds", "e2")},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, CDS, "c1", StateActive)
}

// TestTTLExpiryRemovesWarmingResource ensures a resource that never became
// active is also evicted when its TTL fires.
func TestTTLExpiryRemovesWarmingResource(t *testing.T) {
	base := time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	clock := NewFakeClock(base)
	m := mustManager(t, ModeDelta, clock)

	c := edsCluster("c1", "1", "missing-eds")
	c.TTL = 2 * time.Second
	if _, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       CDS,
		VersionInfo:   "cv1",
		ResponseNonce: "cn1",
		Resources:     []*Resource{c},
	}); err != nil {
		t.Fatal(err)
	}
	assertState(t, m, CDS, "c1", StateWarming)

	clock.Advance(2 * time.Second)
	assertState(t, m, CDS, "c1", StateAbsent)
}
