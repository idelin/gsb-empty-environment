package epsagg_test

import (
	"fmt"
	"testing"

	"prescreen.local/ps-3587eb7d71/epsagg"
)

func buildPolicyTable(t *testing.T, thresholdPercent, maxEjectPercent int, specs []endpointSpec) *epsagg.RouteTable {
	t.Helper()
	w := newSimWorld(t, epsagg.Config{
		PanicThresholdPercent: thresholdPercent,
		MaxEjectionPercent:    maxEjectPercent,
	})
	const cluster epsagg.ClusterID = "c1"
	w.register(cluster)
	w.heartbeat(cluster)
	for i, spec := range specs {
		if spec.region == "" {
			spec.region = "r"
		}
		if spec.zone == "" {
			spec.zone = "z"
		}
		if !w.upsert(cluster, uint64(i+1), spec) {
			t.Fatalf("setup %s discarded", spec.key)
		}
	}
	return w.advance(0)
}

func spec(key string, health epsagg.Health) endpointSpec {
	return endpointSpec{key: key, health: health}
}

func TestPanicThresholdBoundary(t *testing.T) {
	// At exactly 50% healthy (2/4) the strict "below threshold" rule keeps
	// normal strict filtering: degraded endpoints are ejected.
	table := buildPolicyTable(t, 50, 100, []endpointSpec{
		spec("h1", epsagg.HealthHealthy),
		spec("h2", epsagg.HealthHealthy),
		spec("d1", epsagg.HealthDegraded),
		spec("u1", epsagg.HealthUnhealthy),
	})
	global, ok := panicStatus(table, "global")
	if !ok || global.Active {
		t.Fatalf("2/4 healthy at threshold 50%% must NOT panic, status=%+v ok=%v", global, ok)
	}
	region, ok := panicStatus(table, "region:r")
	if !ok || region.Active {
		t.Fatalf("region 2/4 at threshold 50%% must NOT panic, status=%+v", region)
	}
	routes := routeKeySet(table)
	mustContainKeys(t, routes, "h1", "h2")
	mustNotContainKeys(t, routes, "d1", "u1")
	ejections := ejectionByKey(table)
	if ejections["d1"].Reason != epsagg.EjectDegraded || ejections["d1"].Panic {
		t.Errorf("d1 ejection=%+v want non-panic degraded", ejections["d1"])
	}
	if ejections["u1"].Reason != epsagg.EjectUnhealthy || ejections["u1"].Panic {
		t.Errorf("u1 ejection=%+v want non-panic unhealthy", ejections["u1"])
	}

	// 1/4 healthy (25%) is strictly below 50%: Panic Mode keeps the degraded
	// endpoint and ejects all unhealthy (cap 100% is non-binding).
	table = buildPolicyTable(t, 50, 100, []endpointSpec{
		spec("h1", epsagg.HealthHealthy),
		spec("d1", epsagg.HealthDegraded),
		spec("u1", epsagg.HealthUnhealthy),
		spec("u2", epsagg.HealthUnhealthy),
	})
	if status, _ := panicStatus(table, "global"); !status.Active {
		t.Fatal("1/4 healthy must activate global panic")
	}
	if status, _ := panicStatus(table, "region:r"); !status.Active {
		t.Fatal("1/4 healthy must activate region panic")
	}
	routes = routeKeySet(table)
	mustContainKeys(t, routes, "h1", "d1")
	mustNotContainKeys(t, routes, "u1", "u2")
	ejections = ejectionByKey(table)
	for _, key := range []string{"u1", "u2"} {
		ej, ok := ejections[key]
		if !ok || !ej.Panic || ej.Scope != "global" || ej.Reason != epsagg.EjectUnhealthy {
			t.Errorf("%s ejection=%+v ok=%v want panic-scoped unhealthy", key, ej, ok)
		}
	}
	if degraded, ok := findRoute(table, "d1"); !ok || degraded.Health != epsagg.HealthDegraded {
		t.Errorf("degraded fallback endpoint missing or wrong health: %+v", degraded)
	}

	// Exact boundary around 1/3 with a configurable threshold: 33% does not
	// trigger (100 < 99 is false), 34% does (100 < 102 is true).
	third := []endpointSpec{
		spec("h", epsagg.HealthHealthy),
		spec("d", epsagg.HealthDegraded),
		spec("u", epsagg.HealthUnhealthy),
	}
	normal := buildPolicyTable(t, 33, 100, third)
	if status, _ := panicStatus(normal, "region:r"); status.Active {
		t.Error("1/3 healthy at threshold 33% must be normal (exact boundary)")
	}
	if _, ok := findRoute(normal, "d"); ok {
		t.Error("normal mode must eject degraded endpoint at 1/3 / threshold 33")
	}
	panicked := buildPolicyTable(t, 34, 100, third)
	if status, _ := panicStatus(panicked, "region:r"); !status.Active {
		t.Error("1/3 healthy at threshold 34% must trigger panic")
	}
	if _, ok := findRoute(panicked, "d"); !ok {
		t.Error("panic mode must retain degraded endpoint as fallback capacity")
	}
}

func TestPanicMaxEjectionPercentCap(t *testing.T) {
	// N=10, 2 healthy (20% -> panic), 8 unhealthy. maxEjectionPercent=20
	// gives cap = floor(10*20/100) = 2: exactly the two deterministically
	// smallest ids are ejected; the other six unhealthy are retained.
	specs := []endpointSpec{spec("h0", epsagg.HealthHealthy), spec("h1", epsagg.HealthHealthy)}
	for i := 0; i < 8; i++ {
		specs = append(specs, spec(fmt.Sprintf("u%02d", i), epsagg.HealthUnhealthy))
	}
	table := buildPolicyTable(t, 50, 20, specs)
	if status, _ := panicStatus(table, "global"); !status.Active {
		t.Fatal("2/10 healthy must trigger panic")
	}
	ejections := ejectionByKey(table)
	if len(ejections) != 2 {
		t.Fatalf("ejected count=%d want 2 (cap); records=%v", len(ejections), ejections)
	}
	for _, key := range []string{"u00", "u01"} {
		ej, ok := ejections[key]
		if !ok {
			t.Errorf("expected capped ejection of %s (deterministic id order)", key)
			continue
		}
		if !ej.Panic || ej.Reason != epsagg.EjectUnhealthy {
			t.Errorf("%s ejection=%+v want panic unhealthy", key, ej)
		}
	}
	for _, banned := range []string{"u02", "u03", "u04", "u05", "u06", "u07"} {
		if _, ejected := ejections[banned]; ejected {
			t.Errorf("%s must be retained under the ejection cap", banned)
		}
		route, ok := findRoute(table, banned)
		if !ok {
			t.Errorf("%s missing from routes", banned)
			continue
		}
		if !route.PanicRetained || route.PanicScope != "global" {
			t.Errorf("%s route=%+v want PanicRetained/global", banned, route)
		}
	}
	routes := routeKeySet(table)
	if len(routes) != 8 {
		t.Errorf("routed count=%d want 8 (2 healthy + 6 cap-overflow unhealthy)", len(routes))
	}

	// Cap-weighted retained unhealthy endpoints get the reduced health weight.
	set := table.Select(epsagg.Locality{Region: "r", Zone: "z"})
	weights := make(map[string]int)
	for _, entry := range set.Entries {
		weights[entry.Route.Key] = entry.Weight
	}
	if weights["h0"] != 100 {
		t.Errorf("healthy weight=%d want 100", weights["h0"])
	}
	if weights["u02"] != 25 {
		t.Errorf("panic-retained weight=%d want 25 (25%% health factor)", weights["u02"])
	}

	// Floor semantics: N=7, pct=30 -> cap = floor(2.1) = 2.
	floorSpecs := []endpointSpec{spec("h", epsagg.HealthHealthy)}
	for i := 0; i < 6; i++ {
		floorSpecs = append(floorSpecs, spec(fmt.Sprintf("v%02d", i), epsagg.HealthUnhealthy))
	}
	floorTable := buildPolicyTable(t, 50, 30, floorSpecs)
	if got := len(floorTable.Ejections); got != 2 {
		t.Errorf("floor cap ejections=%d want 2", got)
	}

	// maxEjectionPercent=0 is a valid hard cap: nothing is ejected, all
	// unhealthy candidates are retained with PanicRetained marks.
	zeroTable := buildPolicyTable(t, 50, 0, []endpointSpec{
		spec("h", epsagg.HealthHealthy),
		spec("u0", epsagg.HealthUnhealthy),
		spec("u1", epsagg.HealthUnhealthy),
	})
	if len(zeroTable.Ejections) != 0 {
		t.Errorf("zero cap must eject nothing, got %+v", zeroTable.Ejections)
	}
	for _, key := range []string{"u0", "u1"} {
		route, ok := findRoute(zeroTable, key)
		if !ok || !route.PanicRetained {
			t.Errorf("%s must be panic-retained under zero cap: ok=%v route=%+v", key, ok, route)
		}
	}
}

func TestGlobalPanicRelaxesNonPanicRegions(t *testing.T) {
	specs := []endpointSpec{
		// region r1: 1 healthy / 8 -> regional panic.
		{key: "a-h", region: "r1", zone: "z1", health: epsagg.HealthHealthy},
		{key: "a-d", region: "r1", zone: "z1", health: epsagg.HealthDegraded},
	}
	for i := 0; i < 6; i++ {
		specs = append(specs, endpointSpec{
			key: fmt.Sprintf("a-u%02d", i), region: "r1", zone: "z1", health: epsagg.HealthUnhealthy,
		})
	}
	// region r2: 4 healthy + 1 degraded (80% healthy -> region normal, where the
	// degraded endpoint would normally be ejected).
	for i := 0; i < 4; i++ {
		specs = append(specs, endpointSpec{
			key: fmt.Sprintf("b-h%d", i), region: "r2", zone: "z2", health: epsagg.HealthHealthy,
		})
	}
	specs = append(specs, endpointSpec{key: "b-d", region: "r2", zone: "z2", health: epsagg.HealthDegraded})

	table := buildPolicyTable(t, 50, 100, specs) // global healthy 5/13 ~= 38%

	if global, ok := panicStatus(table, "global"); !ok || !global.Active {
		t.Fatalf("global panic expected (5/13): %+v ok=%v", global, ok)
	}
	if r1, _ := panicStatus(table, "region:r1"); !r1.Active {
		t.Error("region r1 should be in panic (1/8)")
	}
	if r2, _ := panicStatus(table, "region:r2"); r2.Active {
		t.Errorf("region r2 should be normal (4/5=80%%): %+v", r2)
	}

	ejections := ejectionByKey(table)
	if len(ejections) != 6 {
		t.Fatalf("global panic cap=100 should eject exactly 6 r1 unhealthy; got %d: %v", len(ejections), ejections)
	}
	for i := 0; i < 6; i++ {
		key := fmt.Sprintf("a-u%02d", i)
		ej, ok := ejections[key]
		if !ok || !ej.Panic || ej.Scope != "global" {
			t.Errorf("%s not globally panic-ejected: %+v ok=%v", key, ej, ok)
		}
	}

	routes := routeKeySet(table)
	// The global fallback keeps BOTH degraded endpoints, including b-d in the
	// otherwise-healthy region r2.
	mustContainKeys(t, routes, "a-h", "a-d", "b-d", "b-h0", "b-h1", "b-h2", "b-h3")
	mustNotContainKeys(t, routes, "a-u00", "a-u01", "a-u02", "a-u03", "a-u04", "a-u05")

	bd, ok := findRoute(table, "b-d")
	if !ok || bd.Health != epsagg.HealthDegraded || bd.PanicRetained || bd.PanicScope != "global" {
		t.Errorf("b-d should be retained as global-panic degraded fallback, got ok=%v route=%+v", ok, bd)
	}
	set := table.Select(epsagg.Locality{Region: "r2", Zone: "z2"})
	for _, entry := range set.Entries {
		if entry.Route.Key == "b-d" && entry.Weight != 50 {
			t.Errorf("b-d degraded weight=%d want 50", entry.Weight)
		}
	}
}
