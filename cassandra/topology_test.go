package cassandra

import "testing"

func testTopology(t *testing.T) *Topology {
	t.Helper()
	nodes := []Node{
		{Address: "dc1-a", DC: "dc1", Rack: "r1"},
		{Address: "dc1-b", DC: "dc1", Rack: "r2"},
		{Address: "dc1-c", DC: "dc1", Rack: "r3"},
		{Address: "dc2-a", DC: "dc2", Rack: "r1"},
		{Address: "dc2-b", DC: "dc2", Rack: "r2"},
		{Address: "dc2-c", DC: "dc2", Rack: "r3"},
	}
	topology, err := NewTopology(nodes)
	if err != nil {
		t.Fatalf("NewTopology: %v", err)
	}
	return topology
}

func TestReplicaPlacementPerDCAndStable(t *testing.T) {
	topology := testTopology(t)
	rf := map[string]int{"dc1": 3, "dc2": 2}

	first, err := topology.ReplicasFor("order-123", rf)
	if err != nil {
		t.Fatalf("ReplicasFor: %v", err)
	}
	if len(first) != 5 {
		t.Fatalf("expected 5 replicas, got %d", len(first))
	}
	second, err := topology.ReplicasFor("order-123", rf)
	if err != nil {
		t.Fatalf("ReplicasFor repeat: %v", err)
	}
	if !equalStrings(first, second) {
		t.Fatalf("placement must be deterministic: %v vs %v", first, second)
	}

	counts := map[string]int{}
	racks := map[string]map[string]bool{}
	for _, address := range first {
		node, ok := topology.Lookup(address)
		if !ok {
			t.Fatalf("unknown replica %q", address)
		}
		counts[node.DC]++
		if racks[node.DC] == nil {
			racks[node.DC] = map[string]bool{}
		}
		racks[node.DC][node.Rack] = true
	}
	if counts["dc1"] != 3 || counts["dc2"] != 2 {
		t.Fatalf("unexpected per-DC counts: %v", counts)
	}
	if len(racks["dc1"]) != 3 || len(racks["dc2"]) != 2 {
		t.Fatalf("replicas must prefer distinct racks: %v", racks)
	}
}

func TestReplicaPlacementRejectsOversubscribedRF(t *testing.T) {
	topology := testTopology(t)
	if _, err := topology.ReplicasFor("k", map[string]int{"dc1": 9}); err == nil {
		t.Fatal("RF larger than node count must fail")
	}
}

func equalStrings(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
