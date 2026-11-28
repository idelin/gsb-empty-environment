package xdsbalancer

import (
	"sort"
	"testing"
)

func testRing(t *testing.T, endpoints []RingEndpoint) *RingHash {
	t.Helper()
	ring, err := NewRingHash(RingHashConfig{
		MinRingSize: 16,
		MaxRingSize: 64,
		RingSize:    32,
		Endpoints:   endpoints,
	})
	if err != nil {
		t.Fatal(err)
	}
	return ring
}

func TestRingHashDeterministicAndWeighted(t *testing.T) {
	t.Parallel()
	endpoints := []RingEndpoint{
		{ID: "a", Weight: 1},
		{ID: "b", Weight: 3},
	}
	first := testRing(t, endpoints)
	second := testRing(t, endpoints)

	firstSnapshot := first.Snapshot()
	secondSnapshot := second.Snapshot()
	if len(firstSnapshot) != 32 {
		t.Fatalf("ring has %d points, want 32", len(firstSnapshot))
	}
	if len(firstSnapshot) != len(secondSnapshot) {
		t.Fatal("ring sizes differ")
	}
	for i := range firstSnapshot {
		if firstSnapshot[i] != secondSnapshot[i] {
			t.Fatalf("point %d differs: %+v != %+v", i, firstSnapshot[i], secondSnapshot[i])
		}
	}

	counts := map[string]int{}
	for _, point := range firstSnapshot {
		counts[point.EndpointID]++
	}
	if counts["a"] != 8 || counts["b"] != 24 {
		t.Fatalf("weighted point counts = %+v, want a=8 b=24", counts)
	}
}

func TestRingHashClockwiseSkipsEjectedAndTransientFailure(t *testing.T) {
	t.Parallel()
	ring := testRing(t, []RingEndpoint{
		{ID: "a"},
		{ID: "b"},
		{ID: "c"},
	})
	points := ring.Snapshot()

	start := -1
	for i, point := range points {
		if point.EndpointID == "a" {
			start = i
			break
		}
	}
	if start < 0 {
		t.Fatal("no virtual node for a")
	}
	hash := points[start].Hash

	first, err := ring.PickHashWithFilter(hash, func(endpoint RingEndpoint) bool {
		return endpoint.available(true)
	})
	if err != nil {
		t.Fatal(err)
	}
	if first.ID != "a" {
		t.Fatalf("hash hit %q, want a", first.ID)
	}

	if !ring.SetEjected("a", true) {
		t.Fatal("failed to eject a")
	}
	want := ""
	for offset := 1; offset <= len(points); offset++ {
		id := points[(start+offset)%len(points)].EndpointID
		if id != "a" {
			want = id
			break
		}
	}
	got, err := ring.PickHashWithFilter(hash, func(endpoint RingEndpoint) bool {
		return endpoint.available(true)
	})
	if err != nil {
		t.Fatal(err)
	}
	if got.ID != want {
		t.Fatalf("after ejection selected %q, want clockwise %q", got.ID, want)
	}

	if !ring.UpdateHealth(want, HealthTransientFailure) {
		t.Fatal("failed to update health")
	}
	next, err := ring.PickHashWithFilter(hash, func(endpoint RingEndpoint) bool {
		return endpoint.available(true)
	})
	if err != nil {
		t.Fatal(err)
	}
	if next.ID == "a" || next.ID == want {
		t.Fatalf("selected unavailable endpoint %q", next.ID)
	}
}

func TestRingHashRebuildKeepsUnchangedVirtualNodes(t *testing.T) {
	t.Parallel()
	ring := testRing(t, []RingEndpoint{{ID: "a"}, {ID: "b"}})
	before := ring.Snapshot()

	if err := ring.Rebuild([]RingEndpoint{{ID: "b", Weight: 1}}); err != nil {
		t.Fatal(err)
	}
	after := ring.Snapshot()
	afterB := map[uint64]bool{}
	for _, point := range after {
		afterB[point.Hash] = true
	}
	for _, point := range before {
		if point.EndpointID == "b" && !afterB[point.Hash] {
			t.Fatalf("b virtual node hash %d moved", point.Hash)
		}
	}
	if ring.RingSize() != 32 {
		t.Fatalf("ring size changed to %d, want 32", ring.RingSize())
	}
}

func TestRingHashBoundsAndWrap(t *testing.T) {
	t.Parallel()
	ring, err := NewRingHash(RingHashConfig{
		MinRingSize: 8,
		MaxRingSize: 12,
		Endpoints:   []RingEndpoint{{ID: "a"}, {ID: "b"}},
	})
	if err != nil {
		t.Fatal(err)
	}
	if ring.RingSize() < 8 || ring.RingSize() > 12 {
		t.Fatalf("ring size %d outside [8,12]", ring.RingSize())
	}

	points := ring.Snapshot()
	sort.Slice(points, func(i, j int) bool { return points[i].Hash < points[j].Hash })
	got, err := ring.PickHashWithFilter(points[len(points)-1].Hash+1, nil)
	if err != nil {
		t.Fatal(err)
	}
	if got.ID != points[0].EndpointID {
		t.Fatalf("wrap selected %q, want %q", got.ID, points[0].EndpointID)
	}
}

func TestRingHashStrictHealthyVersusServing(t *testing.T) {
	t.Parallel()
	ring := testRing(t, []RingEndpoint{
		{ID: "degraded", Health: HealthDegraded},
		{ID: "healthy", Health: HealthHealthy},
	})
	if got, err := ring.PickServing("key"); err != nil || got.ID == "" {
		t.Fatalf("serving pick failed: %+v %v", got, err)
	}
	if got, err := ring.Pick("key"); err != nil || got.ID != "healthy" {
		t.Fatalf("strict pick = %+v, %v; want healthy", got, err)
	}
}
