package xdsclient

import "testing"

func mustManager(t *testing.T, mode Mode, clock Clock) *Manager {
	t.Helper()
	m, err := NewManager(mode, WithClock(clock))
	if err != nil {
		t.Fatalf("NewManager: %v", err)
	}
	return m
}

func listener(name, version string, routes ...string) *Resource {
	return &Resource{Name: name, Type: LDS, Version: version, RouteConfigNames: routes}
}

func route(name, version string, clusters ...string) *Resource {
	return &Resource{Name: name, Type: RDS, Version: version, ClusterNames: clusters}
}

func staticCluster(name, version string) *Resource {
	return &Resource{Name: name, Type: CDS, Version: version}
}

func edsCluster(name, version, edsName string) *Resource {
	return &Resource{Name: name, Type: CDS, Version: version, EDSClusterName: edsName}
}

func endpoints(name, version string) *Resource {
	return &Resource{
		Name:      name,
		Type:      EDS,
		Version:   version,
		Endpoints: []Endpoint{{Address: "10.0.0.1", Port: 8080}},
	}
}

func assertACK(t *testing.T, req *DiscoveryRequest, wantVersion, wantNonce string) {
	t.Helper()
	if req == nil {
		t.Fatal("expected request, got nil")
	}
	if req.IsNACK() {
		t.Fatalf("expected ACK, got NACK: %s", req.ErrorDetail.Message)
	}
	if req.VersionInfo != wantVersion {
		t.Fatalf("ACK version_info = %q, want %q", req.VersionInfo, wantVersion)
	}
	if req.ResponseNonce != wantNonce {
		t.Fatalf("ACK response_nonce = %q, want %q", req.ResponseNonce, wantNonce)
	}
}

func assertNACK(t *testing.T, req *DiscoveryRequest, wantVersion, wantNonce string) {
	t.Helper()
	if req == nil {
		t.Fatal("expected request, got nil")
	}
	if !req.IsNACK() {
		t.Fatal("expected NACK, got ACK")
	}
	if req.VersionInfo != wantVersion {
		t.Fatalf("NACK version_info = %q, want last ACKed %q", req.VersionInfo, wantVersion)
	}
	if req.ResponseNonce != wantNonce {
		t.Fatalf("NACK response_nonce = %q, want current nonce %q", req.ResponseNonce, wantNonce)
	}
	if req.ErrorDetail == nil || req.ErrorDetail.Message == "" {
		t.Fatal("NACK must carry a non-empty error_detail")
	}
}

func assertState(t *testing.T, m *Manager, typ ResourceType, name string, want LifecycleState) {
	t.Helper()
	got, err := m.ResourceState(typ, name)
	if err != nil {
		t.Fatalf("ResourceState: %v", err)
	}
	if got != want {
		t.Fatalf("resource %s/%s state = %v, want %v", typ, name, got, want)
	}
}

// TestSotWOmissionDeletes covers requirement 1: on SotW streams a resource
// omitted from the next full-set response is deleted.
func TestSotWOmissionDeletes(t *testing.T) {
	t.Run("wildcard stream", func(t *testing.T) {
		m := mustManager(t, ModeSotW, SystemClock{})
		if err := m.SetWildcard(LDS, true); err != nil {
			t.Fatal(err)
		}

		req, err := m.HandleResponse(&DiscoveryResponse{
			TypeURL:       LDS,
			VersionInfo:   "v1",
			ResponseNonce: "n1",
			Resources:     []*Resource{listener("l1", ""), listener("l2", "")},
		})
		if err != nil {
			t.Fatal(err)
		}
		assertACK(t, req, "v1", "n1")
		assertState(t, m, LDS, "l1", StateActive)
		assertState(t, m, LDS, "l2", StateActive)

		// The second full set only carries l1: l2 is omitted and must vanish.
		req, err = m.HandleResponse(&DiscoveryResponse{
			TypeURL:       LDS,
			VersionInfo:   "v2",
			ResponseNonce: "n2",
			Resources:     []*Resource{listener("l1", "")},
		})
		if err != nil {
			t.Fatal(err)
		}
		assertACK(t, req, "v2", "n2")
		assertState(t, m, LDS, "l1", StateActive)
		assertState(t, m, LDS, "l2", StateAbsent)
	})

	t.Run("explicit stream deletes subscribed omissions only", func(t *testing.T) {
		m := mustManager(t, ModeSotW, SystemClock{})
		if err := m.Subscribe(LDS, "l1", "l2"); err != nil {
			t.Fatal(err)
		}

		if _, err := m.HandleResponse(&DiscoveryResponse{
			TypeURL:       LDS,
			VersionInfo:   "v1",
			ResponseNonce: "n1",
			Resources:     []*Resource{listener("l1", ""), listener("l2", "")},
		}); err != nil {
			t.Fatal(err)
		}

		req, err := m.HandleResponse(&DiscoveryResponse{
			TypeURL:       LDS,
			VersionInfo:   "v2",
			ResponseNonce: "n2",
			Resources:     []*Resource{listener("l1", "")},
		})
		if err != nil {
			t.Fatal(err)
		}
		assertACK(t, req, "v2", "n2")
		assertState(t, m, LDS, "l1", StateActive)
		assertState(t, m, LDS, "l2", StateAbsent)

		if req.Wildcard {
			t.Fatal("explicit stream must not report wildcard")
		}
		if len(req.Names) != 2 || req.Names[0] != "l1" || req.Names[1] != "l2" {
			t.Fatalf("ACK resource_names = %v, want [l1 l2]", req.Names)
		}
	})
}

// TestDeltaOmissionKeepsExplicitRemovalDeletes covers requirement 1: Delta
// omission never deletes; only removed_resources does.
func TestDeltaOmissionKeepsExplicitRemovalDeletes(t *testing.T) {
	m := mustManager(t, ModeDelta, SystemClock{})
	if err := m.SetWildcard(LDS, true); err != nil {
		t.Fatal(err)
	}

	req, err := m.HandleResponse(&DiscoveryResponse{
		TypeURL:       LDS,
		VersionInfo:   "v1",
		ResponseNonce: "n1",
		Resources:     []*Resource{listener("l1", "r1"), listener("l2", "r1")},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertACK(t, req, "v1", "n1")

	// An incremental response that does not mention l2 keeps it.
	req, err = m.HandleResponse(&DiscoveryResponse{
		TypeURL:       LDS,
		VersionInfo:   "v2",
		ResponseNonce: "n2",
		Resources:     []*Resource{listener("l1", "r2")},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertACK(t, req, "v2", "n2")
	assertState(t, m, LDS, "l1", StateActive)
	assertState(t, m, LDS, "l2", StateActive)

	// Explicit removal finally deletes l2.
	req, err = m.HandleResponse(&DiscoveryResponse{
		TypeURL:          LDS,
		VersionInfo:      "v3",
		ResponseNonce:    "n3",
		RemovedResources: []string{"l2"},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertACK(t, req, "v3", "n3")
	assertState(t, m, LDS, "l1", StateActive)
	assertState(t, m, LDS, "l2", StateAbsent)
}
