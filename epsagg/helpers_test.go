package epsagg_test

import (
	"fmt"
	"testing"
	"time"

	"prescreen.local/ps-3587eb7d71/epsagg"
)

var simBaseTime = time.Date(2026, 12, 2, 10, 0, 0, 0, time.UTC)

type endpointSpec struct {
	key    string
	region string
	zone   string
	weight int
	health epsagg.Health
}

type simWorld struct {
	t   *testing.T
	clk *epsagg.FakeClock
	eng *epsagg.Engine
	rv  map[epsagg.ClusterID]uint64
}

func newSimWorld(t *testing.T, cfg epsagg.Config) *simWorld {
	t.Helper()
	clk := epsagg.NewFakeClock(simBaseTime)
	cfg.Now = clk.Now
	return &simWorld{
		t:   t,
		clk: clk,
		eng: epsagg.NewEngine(cfg),
		rv:  make(map[epsagg.ClusterID]uint64),
	}
}

func (w *simWorld) register(ids ...epsagg.ClusterID) {
	w.t.Helper()
	for _, id := range ids {
		w.eng.RegisterClusterAt(id, w.clk.Now())
	}
}

func (w *simWorld) heartbeat(ids ...epsagg.ClusterID) {
	w.t.Helper()
	for _, id := range ids {
		if err := w.eng.Heartbeat(id); err != nil {
			w.t.Fatalf("heartbeat %q: %v", id, err)
		}
	}
}

// advance moves the fake clock by d and rebuilds the table.
func (w *simWorld) advance(d time.Duration) *epsagg.RouteTable {
	w.t.Helper()
	w.clk.Advance(d)
	return w.eng.Tick()
}

func (w *simWorld) event(cluster epsagg.ClusterID, rv uint64, ev epsagg.Event) bool {
	w.t.Helper()
	ev.Cluster = cluster
	ev.RV = rv
	ok, err := w.eng.ApplyEvent(ev)
	if err != nil {
		w.t.Fatalf("ApplyEvent cluster=%s rv=%d: %v", cluster, rv, err)
	}
	return ok
}

func (w *simWorld) upsert(cluster epsagg.ClusterID, rv uint64, spec endpointSpec) bool {
	ep := epsagg.Endpoint{
		Key:     spec.key,
		Address: fmt.Sprintf("%s-%s", cluster, spec.key),
		Region:  spec.region,
		Zone:    spec.zone,
		Weight:  spec.weight,
		Health:  spec.health,
	}
	return w.event(cluster, rv, epsagg.Event{Type: epsagg.EventUpsert, Endpoint: ep})
}

func (w *simWorld) delete(cluster epsagg.ClusterID, rv uint64, key string) bool {
	return w.event(cluster, rv, epsagg.Event{Type: epsagg.EventDelete, Key: key})
}

// addHealthyEndpoints adds n healthy endpoints in region r / zone z with
// automatic monotonic RVs for the cluster.
func (w *simWorld) addHealthyEndpoints(cluster epsagg.ClusterID, n int) {
	w.t.Helper()
	for i := 0; i < n; i++ {
		w.rv[cluster]++
		key := fmt.Sprintf("%s-ep-%d", cluster, i)
		if !w.upsert(cluster, w.rv[cluster], endpointSpec{
			key: key, region: "r", zone: "z", health: epsagg.HealthHealthy,
		}) {
			w.t.Fatalf("setup upsert %s/%s was discarded", cluster, key)
		}
	}
}

func routeKeySet(table *epsagg.RouteTable) map[string]bool {
	out := make(map[string]bool, len(table.Routes))
	for _, route := range table.Routes {
		out[route.Key] = true
	}
	return out
}

func findRoute(table *epsagg.RouteTable, key string) (epsagg.RouteEndpoint, bool) {
	for _, route := range table.Routes {
		if route.Key == key {
			return route, true
		}
	}
	return epsagg.RouteEndpoint{}, false
}

func ejectionByKey(table *epsagg.RouteTable) map[string]epsagg.Ejection {
	out := make(map[string]epsagg.Ejection, len(table.Ejections))
	for _, ejection := range table.Ejections {
		out[ejection.Key] = ejection
	}
	return out
}

func routesOfCluster(table *epsagg.RouteTable, cluster epsagg.ClusterID) []epsagg.RouteEndpoint {
	var out []epsagg.RouteEndpoint
	for _, route := range table.Routes {
		if route.Cluster == cluster {
			out = append(out, route)
		}
	}
	return out
}

func ejectionsOfCluster(table *epsagg.RouteTable, cluster epsagg.ClusterID) []epsagg.Ejection {
	var out []epsagg.Ejection
	for _, ejection := range table.Ejections {
		if ejection.Cluster == cluster {
			out = append(out, ejection)
		}
	}
	return out
}

func clusterView(table *epsagg.RouteTable, id epsagg.ClusterID) (epsagg.ClusterView, bool) {
	for _, view := range table.Clusters {
		if view.ID == id {
			return view, true
		}
	}
	return epsagg.ClusterView{}, false
}

func panicStatus(table *epsagg.RouteTable, scope string) (epsagg.PanicStatus, bool) {
	for _, status := range table.Panic {
		if status.Scope == scope {
			return status, true
		}
	}
	return epsagg.PanicStatus{}, false
}

func mustContainKeys(t *testing.T, got map[string]bool, want ...string) {
	t.Helper()
	for _, key := range want {
		if !got[key] {
			t.Errorf("expected route %q in table; routes=%v", key, sortedKeys(got))
		}
	}
}

func mustNotContainKeys(t *testing.T, got map[string]bool, banned ...string) {
	t.Helper()
	for _, key := range banned {
		if got[key] {
			t.Errorf("route %q must not be present; routes=%v", key, sortedKeys(got))
		}
	}
}

func sortedKeys(set map[string]bool) []string {
	keys := make([]string, 0, len(set))
	for key := range set {
		keys = append(keys, key)
	}
	for i := 0; i < len(keys); i++ {
		for j := i + 1; j < len(keys); j++ {
			if keys[j] < keys[i] {
				keys[i], keys[j] = keys[j], keys[i]
			}
		}
	}
	return keys
}

// runKeepaliveSteps advances d in steps steps, heartbeating alive clusters
// after each tick so their leases stay Active while lost clusters go silent.
func runKeepaliveSteps(w *simWorld, steps int, step time.Duration, alive ...epsagg.ClusterID) *epsagg.RouteTable {
	var table *epsagg.RouteTable
	for i := 0; i < steps; i++ {
		table = w.advance(step)
		w.heartbeat(alive...)
	}
	return table
}
