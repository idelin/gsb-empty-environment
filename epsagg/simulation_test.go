package epsagg_test

import (
	"testing"
	"time"

	"prescreen.local/ps-3587eb7d71/epsagg"
)

// TestEndToEndDeterministicSimulation drives a scripted multi-cluster
// timeline with a fake clock and asserts the full behaviour chain:
// watermark discard -> topology fallback -> Panic Mode relaxation ->
// lease Stale/grace ejection -> strict-majority partition freeze ->
// recovery lifts the freeze and ejection resumes.
func TestEndToEndDeterministicSimulation(t *testing.T) {
	w := newSimWorld(t, epsagg.Config{
		LeaseTimeout:          leaseTimeout,
		StaleGrace:            staleGrace,
		PanicThresholdPercent: 50,
		MaxEjectionPercent:    100,
	})
	const (
		cEast epsagg.ClusterID = "c-east"
		cWest epsagg.ClusterID = "c-west"
		cEdge epsagg.ClusterID = "c-edge"
		az1                    = "e-az1"
		az2                    = "e-az2"
		w1                     = "e-w1"
		w2                     = "e-w2"
		edge1                  = "e-edge1"
	)
	w.register(cEast, cWest, cEdge)
	w.heartbeat(cEast, cWest, cEdge)

	// ---- Phase 1: baseline slices across three regions / zones ----
	w.upsert(cEast, 1, endpointSpec{key: az1, region: "us-east", zone: "az-a", health: epsagg.HealthHealthy})
	w.upsert(cEast, 2, endpointSpec{key: az2, region: "us-east", zone: "az-b", health: epsagg.HealthHealthy})
	w.upsert(cWest, 1, endpointSpec{key: w1, region: "us-west", zone: "az-c", health: epsagg.HealthHealthy})
	w.upsert(cWest, 2, endpointSpec{key: w2, region: "us-west", zone: "az-c", health: epsagg.HealthHealthy})
	w.upsert(cEdge, 1, endpointSpec{key: edge1, region: "ap-south", zone: "az-d", health: epsagg.HealthHealthy})

	base := w.advance(0)
	logTable(t, "t=0 baseline", base)
	if len(base.Routes) != 5 || len(base.Ejections) != 0 {
		t.Fatalf("baseline routes=%d ejections=%d want 5/0", len(base.Routes), len(base.Ejections))
	}
	locEast := epsagg.Locality{Region: "us-east", Zone: "az-a"}
	if tier, ok := base.Select(locEast).PreferredTier(); !ok || tier != epsagg.TierSameAZ {
		t.Fatalf("baseline preferred tier=%v ok=%v want same-az", tier, ok)
	}

	// ---- Phase 2: async reordering + health storm in us-east ----
	// Delayed old versions must be dropped and must not create ghost routes.
	if w.upsert(cEast, 1, endpointSpec{key: "ghost-old", region: "us-east", zone: "az-a", health: epsagg.HealthHealthy}) {
		t.Fatal("stale RV1 event after RV2 must be discarded")
	}
	w.upsert(cEast, 3, endpointSpec{key: az1, region: "us-east", zone: "az-a", health: epsagg.HealthUnhealthy})
	w.upsert(cEast, 4, endpointSpec{key: az2, region: "us-east", zone: "az-b", health: epsagg.HealthUnhealthy})
	if w.upsert(cEast, 2, endpointSpec{key: "ghost-dup", region: "us-east", zone: "az-b", health: epsagg.HealthHealthy}) {
		t.Fatal("duplicate RV2 event must be discarded")
	}

	eastStorm := w.advance(0)
	logTable(t, "t=0 us-east health storm", eastStorm)
	eastRoutes := routeKeySet(eastStorm)
	mustNotContainKeys(t, eastRoutes, az1, az2, "ghost-old", "ghost-dup")
	mustContainKeys(t, eastRoutes, w1, w2, edge1)
	if status, _ := panicStatus(eastStorm, "region:us-east"); !status.Active {
		t.Fatal("us-east 0/2 healthy must be in regional panic")
	}
	ejections := ejectionByKey(eastStorm)
	if ej := ejections[az1]; !ej.Panic || ej.Scope != "region:us-east" {
		t.Errorf("%s ejection=%+v want regional panic", az1, ej)
	}
	// Topology degradation: with us-east gone, the east locality falls back
	// to cross-region entries.
	if tier, ok := eastStorm.Select(locEast).PreferredTier(); !ok || tier != epsagg.TierCrossRegion {
		t.Fatalf("after east storm preferred tier=%v ok=%v want cross-region", tier, ok)
	}

	// ---- Phase 3: a degraded west endpoint triggers global Panic Mode ----
	w.upsert(cWest, 3, endpointSpec{key: w2, region: "us-west", zone: "az-c", health: epsagg.HealthDegraded})
	degraded := w.advance(0)
	logTable(t, "t=0 global panic fallback", degraded)
	if global, _ := panicStatus(degraded, "global"); !global.Active {
		t.Fatal("global healthy 2/5 (40%) must activate global panic")
	}
	if route, ok := findRoute(degraded, w2); !ok || route.Health != epsagg.HealthDegraded || route.PanicScope != "global" {
		t.Errorf("degraded %s must be retained under global panic: ok=%v route=%+v", w2, ok, route)
	}
	degradedRoutes := routeKeySet(degraded)
	mustContainKeys(t, degradedRoutes, w1, w2, edge1)
	mustNotContainKeys(t, degradedRoutes, az1, az2)

	stats := w.eng.StatsSnapshot()
	if stats.EventsDiscardedRV < 2 {
		t.Errorf("discarded RV events=%d want >=2", stats.EventsDiscardedRV)
	}
	if w.eng.Watermark(cEast) != 4 || w.eng.Watermark(cWest) != 3 || w.eng.Watermark(cEdge) != 1 {
		t.Errorf("watermarks east=%d west=%d edge=%d want 4/3/1",
			w.eng.Watermark(cEast), w.eng.Watermark(cWest), w.eng.Watermark(cEdge))
	}

	// ---- Phase 4: c-west + c-edge lose heartbeats (2 of 3 = majority) ----
	// c-east keeps its lease alive. Drive 5s ticks and renew c-east.
	tick := func() *epsagg.RouteTable {
		table := w.advance(5 * time.Second)
		w.heartbeat(cEast)
		return table
	}
	tick()         // t=5
	tick()         // t=10 exact timeout boundary for silent clusters
	at15 := tick() // t=15: c-west/c-edge Stale -> strict majority freeze
	logTable(t, "t=15 majority stale -> freeze", at15)

	if !at15.Frozen {
		t.Fatal("2 of 3 clusters lost is strict majority: freeze must engage")
	}
	for _, id := range []epsagg.ClusterID{cWest, cEdge} {
		view, _ := clusterView(at15, id)
		if view.Lease != epsagg.LeaseStale {
			t.Errorf("t=15 %s lease=%v want Stale", id, view.Lease)
		}
	}
	if view, _ := clusterView(at15, cEast); view.Lease != epsagg.LeaseActive {
		t.Errorf("t=15 c-east lease=%v want Active", view.Lease)
	}
	for _, key := range []string{w1, w2, edge1} {
		route, ok := findRoute(at15, key)
		if !ok || !route.Stale {
			t.Errorf("frozen-phase lost-cluster route %s missing/stale: ok=%v %+v", key, ok, route)
		}
	}

	tick()         // t=20
	tick()         // t=25
	at30 := tick() // t=30: grace deadline reached -> Expired, still frozen
	logTable(t, "t=30 expired but frozen", at30)
	if !at30.Frozen {
		t.Fatal("freeze must persist after grace expiry while majority lost")
	}
	for _, id := range []epsagg.ClusterID{cWest, cEdge} {
		view, _ := clusterView(at30, id)
		if view.Lease != epsagg.LeaseExpired {
			t.Errorf("t=30 %s lease=%v want Expired", id, view.Lease)
		}
	}
	for _, key := range []string{w1, w2, edge1} {
		route, ok := findRoute(at30, key)
		if !ok || !route.FrozenProtected {
			t.Errorf("protected route %s missing or unprotected: ok=%v %+v", key, ok, route)
		}
	}
	if len(ejectionsOfCluster(at30, cWest)) != 0 || len(ejectionsOfCluster(at30, cEdge)) != 0 {
		t.Fatal("frozen partition must not record lease ejections for lost clusters")
	}

	// ---- Phase 5: c-west recovers; only c-edge remains lost (1/3) ----
	if err := w.eng.Heartbeat(cWest); err != nil { // clock is t=30
		t.Fatal(err)
	}
	final := tick() // t=35
	logTable(t, "t=35 recovery resumes ejection", final)
	if final.Frozen {
		t.Fatal("recovery leaves only 1/3 lost: freeze must lift")
	}
	if _, ok := findRoute(final, edge1); ok {
		t.Error("c-edge expired endpoint must be lease-ejected after freeze lifts")
	}
	edgeEj := ejectionByKey(final)[edge1]
	if edgeEj.Reason != epsagg.EjectLeaseExpired {
		t.Errorf("%s ejection=%+v want lease_expired", edge1, edgeEj)
	}
	for _, key := range []string{w1, w2} {
		route, ok := findRoute(final, key)
		if !ok || route.Stale || route.FrozenProtected || route.Cluster != cWest {
			t.Errorf("recovered c-west route %s not clean: ok=%v %+v", key, ok, route)
		}
	}
	finalRoutes := routeKeySet(final)
	if len(finalRoutes) != 2 || !finalRoutes[w1] || !finalRoutes[w2] {
		t.Errorf("final global routes=%v want exactly {%s,%s}", sortedKeys(finalRoutes), w1, w2)
	}

	t.Logf("simulation completed: final revision=%d routes=%d ejections=%d stats=%+v",
		final.Revision, len(final.Routes), len(final.Ejections), w.eng.StatsSnapshot())
}

func logTable(t *testing.T, label string, table *epsagg.RouteTable) {
	t.Helper()
	keys := make([]string, 0, len(table.Routes))
	for _, route := range table.Routes {
		flags := ""
		if route.Stale {
			flags += " stale"
		}
		if route.FrozenProtected {
			flags += " protected"
		}
		if route.PanicRetained {
			flags += " panic-retained"
		}
		keys = append(keys, route.Key+"["+route.Health.String()+flags+"]")
	}
	t.Logf("%s: rev=%d frozen=%v routes=%v ejections=%d panic=%v",
		label, table.Revision, table.Frozen, keys, len(table.Ejections), table.Panic)
}
