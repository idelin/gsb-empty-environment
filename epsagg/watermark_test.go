package epsagg_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-3587eb7d71/epsagg"
)

func TestWatermarkDiscardsOutOfOrderEvents(t *testing.T) {
	w := newSimWorld(t, epsagg.Config{})
	const clusterA epsagg.ClusterID = "cluster-a"
	const clusterB epsagg.ClusterID = "cluster-b"
	w.register(clusterA, clusterB)
	w.heartbeat(clusterA, clusterB)

	healthySpec := func(key string) endpointSpec {
		return endpointSpec{key: key, region: "us-east", zone: "az-a", health: epsagg.HealthHealthy}
	}

	mustAccept := func(cluster epsagg.ClusterID, rv uint64, spec endpointSpec) {
		t.Helper()
		if !w.upsert(cluster, rv, spec) {
			t.Fatalf("cluster=%s rv=%d key=%s expected accepted", cluster, rv, spec.key)
		}
	}
	mustDrop := func(cluster epsagg.ClusterID, rv uint64, spec endpointSpec) {
		t.Helper()
		if w.upsert(cluster, rv, spec) {
			t.Fatalf("cluster=%s rv=%d key=%s expected stale RV discard", cluster, rv, spec.key)
		}
	}

	// Ordered stream advances the per-cluster watermark 1 -> 2 -> 3.
	mustAccept(clusterA, 1, healthySpec("ep-1"))
	mustAccept(clusterA, 2, healthySpec("ep-2"))
	mustAccept(clusterA, 3, healthySpec("ep-3"))

	// Delayed / duplicate replays of older versions are dropped.
	mustDrop(clusterA, 2, healthySpec("ep-stale-rv2"))
	mustDrop(clusterA, 3, healthySpec("ep-dup-rv3"))

	// A newer event advances the watermark again; a late old event is dropped.
	mustAccept(clusterA, 4, healthySpec("ep-4"))
	mustDrop(clusterA, 2, healthySpec("ep-late-rv2"))

	// Delete ep-1 at RV 5, then a delayed RV 3 upsert must not resurrect it.
	if !w.delete(clusterA, 5, "ep-1") {
		t.Fatal("delete rv5 expected accepted")
	}
	mustDrop(clusterA, 3, healthySpec("ep-1"))

	// Cluster B has an independent watermark: RV 1 is accepted even though
	// cluster A is already at RV 5.
	mustAccept(clusterB, 1, endpointSpec{key: "b-1", region: "eu-west", zone: "az-1", health: epsagg.HealthHealthy})

	// Validation errors are returned and do not advance watermarks.
	if _, err := w.eng.ApplyEvent(epsagg.Event{
		Cluster: "ghost", RV: 1, Type: epsagg.EventUpsert,
		Endpoint: epsagg.Endpoint{Key: "x", Health: epsagg.HealthHealthy},
	}); !errors.Is(err, epsagg.ErrUnknownCluster) {
		t.Fatalf("unknown cluster: want ErrUnknownCluster, got %v", err)
	}
	if _, err := w.eng.ApplyEvent(epsagg.Event{Cluster: clusterA, RV: 9, Type: epsagg.EventType(99)}); !errors.Is(err, epsagg.ErrUnknownEventType) {
		t.Fatalf("bad event type: want ErrUnknownEventType, got %v", err)
	}
	if _, err := w.eng.ApplyEvent(epsagg.Event{Cluster: clusterA, RV: 9, Type: epsagg.EventUpsert}); !errors.Is(err, epsagg.ErrEmptyEndpointKey) {
		t.Fatalf("empty key: want ErrEmptyEndpointKey, got %v", err)
	}

	table := w.advance(0)
	routes := routeKeySet(table)
	mustContainKeys(t, routes, "ep-2", "ep-3", "ep-4", "b-1")
	mustNotContainKeys(t, routes, "ep-1", "ep-stale-rv2", "ep-dup-rv3", "ep-late-rv2")

	if w.eng.Watermark(clusterA) != 5 {
		t.Errorf("cluster A watermark=%d want 5", w.eng.Watermark(clusterA))
	}
	if w.eng.Watermark(clusterB) != 1 {
		t.Errorf("cluster B watermark=%d want 1", w.eng.Watermark(clusterB))
	}

	stats := w.eng.StatsSnapshot()
	if stats.EventsDiscardedRV != 4 {
		t.Errorf("EventsDiscardedRV=%d want 4 (two replays, one late RV2, one post-delete RV3)", stats.EventsDiscardedRV)
	}
	if stats.EventsAccepted != 6 {
		t.Errorf("EventsAccepted=%d want 6 (5 upserts + 1 delete)", stats.EventsAccepted)
	}
	if stats.UpdatesApplied != 5 || stats.DeletesApplied != 1 {
		t.Errorf("Updates=%d Deletes=%d want 5/1", stats.UpdatesApplied, stats.DeletesApplied)
	}
	if stats.EventsReceived != 13 {
		t.Errorf("EventsReceived=%d want 13", stats.EventsReceived)
	}
	if stats.EventsUnknownCluster != 1 || stats.EventsInvalid != 2 {
		t.Errorf("unknown=%d invalid=%d want 1/2", stats.EventsUnknownCluster, stats.EventsInvalid)
	}
}
