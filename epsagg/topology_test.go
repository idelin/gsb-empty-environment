package epsagg_test

import (
	"testing"

	"prescreen.local/ps-3587eb7d71/epsagg"
)

func TestTopologyWeightedHierarchyAndDegradation(t *testing.T) {
	w := newSimWorld(t, epsagg.Config{}) // default tier coefficients 100/40/10
	const cluster epsagg.ClusterID = "c1"
	w.register(cluster)
	w.heartbeat(cluster)

	loc := epsagg.Locality{Region: "us-east", Zone: "az-a"}
	specs := []endpointSpec{
		{key: "az-local", region: "us-east", zone: "az-a", weight: 100, health: epsagg.HealthHealthy},
		{key: "region-peer", region: "us-east", zone: "az-b", weight: 100, health: epsagg.HealthHealthy},
		{key: "cross-remote", region: "us-west", zone: "az-c", weight: 100, health: epsagg.HealthHealthy},
	}
	for i, spec := range specs {
		if !w.upsert(cluster, uint64(i+1), spec) {
			t.Fatalf("setup %s discarded", spec.key)
		}
	}

	table := w.advance(0)
	set := table.Select(loc)

	if tier, ok := set.PreferredTier(); !ok || tier != epsagg.TierSameAZ {
		t.Fatalf("PreferredTier=%v ok=%v want TierSameAZ", tier, ok)
	}
	if got := len(set.TierEntries(epsagg.TierSameAZ)); got != 1 {
		t.Errorf("same-AZ entries=%d want 1", got)
	}
	if got := len(set.TierEntries(epsagg.TierSameRegion)); got != 1 {
		t.Errorf("same-region entries=%d want 1", got)
	}
	if got := len(set.TierEntries(epsagg.TierCrossRegion)); got != 1 {
		t.Errorf("cross-region entries=%d want 1", got)
	}

	weights := make(map[string]int)
	for _, entry := range set.Entries {
		weights[entry.Route.Key] = entry.Weight
	}
	if weights["az-local"] != 100 || weights["region-peer"] != 40 || weights["cross-remote"] != 10 {
		t.Errorf("effective weights=%v want az-local=100 region-peer=40 cross-remote=10", weights)
	}

	// Deterministic weighted stream must reflect the hierarchy preference.
	picker := set.Picker(42)
	counts := make(map[string]int)
	const samples = 1500
	for i := 0; i < samples; i++ {
		entry, ok := picker.Next()
		if !ok {
			t.Fatal("picker returned no entry")
		}
		counts[entry.Route.Key]++
	}
	if counts["az-local"] <= counts["region-peer"] || counts["region-peer"] <= counts["cross-remote"] {
		t.Fatalf("weighted distribution not hierarchy-ordered: %v", counts)
	}
	if counts["az-local"] < 900 {
		t.Errorf("same-AZ picks=%d want ~1000 (dominant)", counts["az-local"])
	}
	if counts["cross-remote"] > 150 {
		t.Errorf("cross-region picks=%d want ~100 (rare)", counts["cross-remote"])
	}

	// The same table viewed from the remote region prefers the remote endpoint.
	remoteSet := table.Select(epsagg.Locality{Region: "us-west", Zone: "az-c"})
	if tier, ok := remoteSet.PreferredTier(); !ok || tier != epsagg.TierSameAZ {
		t.Errorf("remote locality PreferredTier=%v ok=%v want TierSameAZ", tier, ok)
	}

	// Degradation step 1: same-AZ endpoint disappears -> same-region preferred.
	if !w.delete(cluster, 4, "az-local") {
		t.Fatal("delete az-local rejected")
	}
	table = w.advance(0)
	set = table.Select(loc)
	if tier, ok := set.PreferredTier(); !ok || tier != epsagg.TierSameRegion {
		t.Fatalf("after AZ loss PreferredTier=%v ok=%v want TierSameRegion", tier, ok)
	}
	if len(set.TierEntries(epsagg.TierSameAZ)) != 0 {
		t.Error("same-AZ tier should be empty after delete")
	}
	if _, ok := findRoute(table, "az-local"); ok {
		t.Error("deleted az-local still in route table")
	}

	// Degradation step 2: same-region endpoint disappears -> cross-region.
	if !w.delete(cluster, 5, "region-peer") {
		t.Fatal("delete region-peer rejected")
	}
	table = w.advance(0)
	set = table.Select(loc)
	if tier, ok := set.PreferredTier(); !ok || tier != epsagg.TierCrossRegion {
		t.Fatalf("after region loss PreferredTier=%v ok=%v want TierCrossRegion", tier, ok)
	}
	if len(set.Entries) != 1 || set.Entries[0].Route.Key != "cross-remote" {
		t.Fatalf("cross-region fallback entries=%+v want only cross-remote", set.Entries)
	}
	if set.Entries[0].Weight != 10 {
		t.Errorf("fallback weight=%d want 10", set.Entries[0].Weight)
	}
}
