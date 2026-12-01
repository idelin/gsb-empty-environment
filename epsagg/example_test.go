package epsagg_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-3587eb7d71/epsagg"
)

// ExampleEngine shows the minimal importable workflow: register clusters,
// stream versioned EndpointSlice events, advance the deterministic clock and
// select a topology-weighted route set.
func ExampleEngine() {
	clock := epsagg.NewFakeClock(time.Date(2026, 12, 2, 9, 0, 0, 0, time.UTC))
	engine := epsagg.NewEngine(epsagg.Config{
		Now:                   clock.Now,
		LeaseTimeout:          10 * time.Second,
		StaleGrace:            20 * time.Second,
		PanicThresholdPercent: 50,
		MaxEjectionPercent:    50,
	})

	const cluster epsagg.ClusterID = "cluster-a"
	engine.RegisterCluster(cluster)
	_ = engine.Heartbeat(cluster)

	upsert := func(rv uint64, key, zone string, health epsagg.Health) {
		_, err := engine.ApplyEvent(epsagg.Event{
			Cluster: cluster,
			RV:      rv,
			Type:    epsagg.EventUpsert,
			Endpoint: epsagg.Endpoint{
				Key:     key,
				Address: "10.0.0." + key[len(key)-1:],
				Region:  "us-east",
				Zone:    zone,
				Weight:  100,
				Health:  health,
			},
		})
		if err != nil {
			panic(err)
		}
	}

	upsert(1, "svc-az1", "az-a", epsagg.HealthHealthy)
	upsert(2, "svc-az2", "az-b", epsagg.HealthHealthy)

	// A delayed replay of resourceVersion 1 is discarded by the watermark.
	accepted, _ := engine.ApplyEvent(epsagg.Event{
		Cluster:  cluster,
		RV:       1,
		Type:     epsagg.EventUpsert,
		Endpoint: epsagg.Endpoint{Key: "stale-replay", Health: epsagg.HealthHealthy},
	})
	fmt.Println("stale replay accepted:", accepted)

	table := engine.Advance(clock.Now())
	set := table.Select(epsagg.Locality{Region: "us-east", Zone: "az-a"})
	preferred, _ := set.PreferredTier()
	fmt.Println("routes:", len(table.Routes), "preferred:", preferred)
	for _, entry := range set.Entries {
		fmt.Printf("%s tier=%s weight=%d\n", entry.Route.Key, entry.Tier, entry.Weight)
	}

	// Output:
	// stale replay accepted: false
	// routes: 2 preferred: same-az
	// svc-az1 tier=same-az weight=100
	// svc-az2 tier=same-region weight=40
}
