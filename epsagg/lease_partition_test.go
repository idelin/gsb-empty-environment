package epsagg_test

import (
	"testing"
	"time"

	"prescreen.local/ps-3587eb7d71/epsagg"
)

const (
	leaseTimeout = 10 * time.Second
	staleGrace   = 20 * time.Second
)

func newLeaseWorld(t *testing.T, clusters ...epsagg.ClusterID) *simWorld {
	t.Helper()
	w := newSimWorld(t, epsagg.Config{
		LeaseTimeout:          leaseTimeout,
		StaleGrace:            staleGrace,
		PanicThresholdPercent: 50,
		MaxEjectionPercent:    100,
	})
	w.register(clusters...)
	w.heartbeat(clusters...)
	for _, cluster := range clusters {
		w.addHealthyEndpoints(cluster, 2)
	}
	return w
}

// TestLeaseStaleMarksThenGracefulEjection verifies the single-cluster path:
// timeout marks endpoints Stale but keeps them routed through the grace
// period; once the grace deadline passes the cluster is Expired and its
// endpoints are smoothly ejected. A lone lost cluster is not a partition.
func TestLeaseStaleMarksThenGracefulEjection(t *testing.T) {
	clusters := []epsagg.ClusterID{"c1", "c2", "c3", "c4"}
	w := newLeaseWorld(t, clusters...)
	alive := []epsagg.ClusterID{"c1", "c2", "c3"} // c4 stops heartbeating

	table := w.advance(0)
	if table.Frozen {
		t.Fatal("initial table must not be frozen")
	}
	if len(table.Routes) != 8 {
		t.Fatalf("initial routes=%d want 8", len(table.Routes))
	}

	// t=5s: alive clusters renew.
	table = w.advance(5 * time.Second)
	w.heartbeat(alive...)
	if view, _ := clusterView(table, "c4"); view.Lease != epsagg.LeaseActive {
		t.Fatalf("c4 at t=5 lease=%v want Active", view.Lease)
	}

	// t=10s exactly: age equals the timeout; strict comparison keeps Active.
	table = w.advance(5 * time.Second)
	if view, _ := clusterView(table, "c4"); view.Lease != epsagg.LeaseActive {
		t.Fatalf("c4 at exact timeout boundary lease=%v want Active", view.Lease)
	}

	// t=11s: timeout crossed -> Stale; endpoints flagged but still routed.
	table = w.advance(time.Second)
	view, _ := clusterView(table, "c4")
	if view.Lease != epsagg.LeaseStale {
		t.Fatalf("c4 at t=11 lease=%v want Stale", view.Lease)
	}
	if table.Frozen {
		t.Fatal("1 of 4 clusters lost must not freeze ejection")
	}
	c4Routes := routesOfCluster(table, "c4")
	if len(c4Routes) != 2 {
		t.Fatalf("c4 stale routes=%d want 2 retained during grace", len(c4Routes))
	}
	for _, route := range c4Routes {
		if !route.Stale || route.Lease != epsagg.LeaseStale {
			t.Errorf("c4 route %s not marked Stale: %+v", route.Key, route)
		}
	}

	// t=20s: keep alive clusters renewed.
	table = w.advance(9 * time.Second)
	w.heartbeat(alive...)
	if view, _ := clusterView(table, "c4"); view.Lease != epsagg.LeaseStale {
		t.Fatalf("c4 at t=20 lease=%v want Stale (grace until t=30)", view.Lease)
	}

	// t=30s: grace deadline (lastHB 0 + 10s timeout + 20s grace) reached.
	table = w.advance(10 * time.Second)
	view, _ = clusterView(table, "c4")
	if view.Lease != epsagg.LeaseExpired {
		t.Fatalf("c4 at t=30 lease=%v want Expired", view.Lease)
	}
	if table.Frozen {
		t.Fatal("1 of 4 expired clusters must not trigger partition freeze")
	}
	if got := routesOfCluster(table, "c4"); len(got) != 0 {
		t.Errorf("c4 endpoints still routed after grace: %+v", got)
	}
	c4Ejections := ejectionsOfCluster(table, "c4")
	if len(c4Ejections) != 2 {
		t.Fatalf("c4 lease ejections=%d want 2: %+v", len(c4Ejections), c4Ejections)
	}
	for _, ej := range c4Ejections {
		if ej.Reason != epsagg.EjectLeaseExpired {
			t.Errorf("c4 ejection %s reason=%s want lease_expired", ej.Key, ej.Reason)
		}
	}
	if len(table.Routes) != 6 {
		t.Errorf("remaining routes=%d want 6 (3 alive clusters x 2)", len(table.Routes))
	}
}

// TestMajorityLossFreezesEjection verifies the control-plane partition
// protection: 3 of 4 clusters lose their leases (strict majority). Once the
// freeze engages, expired clusters' endpoints stay in the table with
// FrozenProtected marks even long past the grace deadline.
func TestMajorityLossFreezesEjection(t *testing.T) {
	clusters := []epsagg.ClusterID{"c1", "c2", "c3", "c4"}
	w := newLeaseWorld(t, clusters...)
	const keeper epsagg.ClusterID = "c4" // only c4 keeps heartbeating
	w.advance(0)

	// Drive 5s ticks, renewing only c4 after each tick.
	var at15, at30, at60 *epsagg.RouteTable
	for step := 1; step <= 12; step++ {
		table := w.advance(5 * time.Second)
		w.heartbeat(keeper)
		switch step {
		case 3: // t=15s: lost clusters crossed timeout at t=10 -> Stale
			at15 = table
		case 6: // t=30s: grace deadline -> Expired
			at30 = table
		case 12: // t=60s: well past grace
			at60 = table
		}
	}

	for _, id := range []epsagg.ClusterID{"c1", "c2", "c3"} {
		if view, _ := clusterView(at15, id); view.Lease != epsagg.LeaseStale {
			t.Errorf("at t=15 %s lease=%v want Stale", id, view.Lease)
		}
	}
	if !at15.Frozen || at15.FreezeReason != "strict_majority_clusters_lost" {
		t.Fatalf("at t=15 frozen=%v reason=%q want majority freeze", at15.Frozen, at15.FreezeReason)
	}
	for _, id := range []epsagg.ClusterID{"c1", "c2", "c3"} {
		routes := routesOfCluster(at15, id)
		if len(routes) != 2 {
			t.Errorf("at t=15 %s routes=%d want 2 retained", id, len(routes))
		}
	}

	for _, id := range []epsagg.ClusterID{"c1", "c2", "c3"} {
		if view, _ := clusterView(at30, id); view.Lease != epsagg.LeaseExpired {
			t.Errorf("at t=30 %s lease=%v want Expired", id, view.Lease)
		}
	}
	if !at30.Frozen {
		t.Fatal("freeze must remain active at t=30")
	}

	// At t=60 the lost majority's endpoints are still protected in the table.
	if !at60.Frozen {
		t.Fatal("freeze must remain active at t=60")
	}
	if len(at60.Routes) != 8 {
		t.Errorf("frozen table routes=%d want all 8 protected routes", len(at60.Routes))
	}
	for _, id := range []epsagg.ClusterID{"c1", "c2", "c3"} {
		for _, route := range routesOfCluster(at60, id) {
			if !route.Stale || !route.FrozenProtected {
				t.Errorf("protected route %s (%s) flags stale=%v protected=%v",
					route.Key, id, route.Stale, route.FrozenProtected)
			}
		}
	}
	if len(ejectionsOfCluster(at60, "c1")) != 0 ||
		len(ejectionsOfCluster(at60, "c2")) != 0 ||
		len(ejectionsOfCluster(at60, "c3")) != 0 {
		t.Error("no lease ejection may be recorded while majority freeze is active")
	}
	if len(at60.Ejections) != 0 {
		t.Errorf("frozen table must have no ejections, got %+v", at60.Ejections)
	}
	if keeperRoutes := routesOfCluster(at60, keeper); len(keeperRoutes) != 2 {
		t.Errorf("keeper cluster routes=%d want 2", len(keeperRoutes))
	}
}

// TestExactlyHalfLossIsNotMajority checks the strict "more than half" rule:
// 2 lost of 4 is exactly half and must NOT freeze, so grace expiry ejects.
func TestExactlyHalfLossDoesNotFreeze(t *testing.T) {
	clusters := []epsagg.ClusterID{"c1", "c2", "c3", "c4"}
	w := newLeaseWorld(t, clusters...)
	alive := []epsagg.ClusterID{"c3", "c4"} // c1,c2 silent
	w.advance(0)

	table := runKeepaliveSteps(w, 6, 5*time.Second, alive...) // t=30s
	if table.Frozen {
		t.Fatal("2 of 4 lost is exactly half, not a strict majority: freeze must not engage")
	}
	for _, id := range []epsagg.ClusterID{"c1", "c2"} {
		if view, _ := clusterView(table, id); view.Lease != epsagg.LeaseExpired {
			t.Errorf("%s lease=%v want Expired at t=30", id, view.Lease)
		}
		if routes := routesOfCluster(table, id); len(routes) != 0 {
			t.Errorf("%s endpoints=%v must be ejected after grace", id, routes)
		}
		if ejections := ejectionsOfCluster(table, id); len(ejections) != 2 {
			t.Errorf("%s lease ejections=%d want 2", id, len(ejections))
		}
	}
	if len(routesOfCluster(table, "c3")) != 2 || len(routesOfCluster(table, "c4")) != 2 {
		t.Error("alive clusters must keep both endpoints routed")
	}
}

// TestFreezeLiftsAfterRecovery verifies that a heartbeat from one lost
// majority member restores the minority count below the freeze threshold;
// the remaining expired cluster is then ejected and recovered routes clear
// their protection marks.
func TestFreezeLiftsAfterClusterRecovery(t *testing.T) {
	clusters := []epsagg.ClusterID{"c1", "c2", "c3", "c4"}
	w := newLeaseWorld(t, clusters...)
	const keeper epsagg.ClusterID = "c4"
	w.advance(0)

	// Reach t=40s with c1,c2,c3 lost and c4 alive: frozen throughout.
	frozen := runKeepaliveSteps(w, 8, 5*time.Second, keeper)
	if !frozen.Frozen {
		t.Fatal("expected majority freeze at t=40")
	}
	if len(routesOfCluster(frozen, "c1")) != 2 {
		t.Fatal("c1 endpoints should be protected while frozen")
	}

	// c1 recovers at t=40 with a fresh heartbeat.
	if err := w.eng.HeartbeatAt("c1", w.clk.Now()); err != nil {
		t.Fatal(err)
	}

	// Two more ticks to t=50, keeping c1 and c4 alive.
	table := runKeepaliveSteps(w, 2, 5*time.Second, "c1", keeper)
	if table.Frozen {
		t.Fatal("after c1 recovery lost=2/4 (exact half): freeze must lift")
	}
	c1Routes := routesOfCluster(table, "c1")
	if len(c1Routes) != 2 {
		t.Errorf("recovered c1 routes=%d want 2", len(c1Routes))
	}
	for _, route := range c1Routes {
		if route.Stale || route.FrozenProtected || route.Lease != epsagg.LeaseActive {
			t.Errorf("recovered c1 route %s not clean: %+v", route.Key, route)
		}
	}
	for _, id := range []epsagg.ClusterID{"c2", "c3"} {
		if routes := routesOfCluster(table, id); len(routes) != 0 {
			t.Errorf("still-lost %s endpoints must be ejected after freeze lifts: %+v", id, routes)
		}
		if ejections := ejectionsOfCluster(table, id); len(ejections) != 2 {
			t.Errorf("%s ejections=%d want 2 lease_expired", id, len(ejections))
		}
	}
}
