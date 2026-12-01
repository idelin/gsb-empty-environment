// Command eps-sim runs a deterministic, scripted multi-cluster EndpointSlice
// aggregation scenario against the epsagg engine and prints the generated
// global route table at each checkpoint. It has no external dependencies.
package main

import (
	"fmt"
	"os"
	"time"

	"prescreen.local/ps-3587eb7d71/epsagg"
)

func main() {
	base := time.Date(2026, 12, 2, 10, 0, 0, 0, time.UTC)
	clock := epsagg.NewFakeClock(base)
	engine := epsagg.NewEngine(epsagg.Config{
		Now:                   clock.Now,
		LeaseTimeout:          10 * time.Second,
		StaleGrace:            20 * time.Second,
		PanicThresholdPercent: 50,
		MaxEjectionPercent:    20,
	})

	east := epsagg.ClusterID("cn-east")
	west := epsagg.ClusterID("cn-west")
	south := epsagg.ClusterID("cn-south")
	for _, cluster := range []epsagg.ClusterID{east, west, south} {
		engine.RegisterCluster(cluster)
		if err := engine.Heartbeat(cluster); err != nil {
			fatal(err)
		}
	}

	upsert := func(cluster epsagg.ClusterID, rv uint64, key, region, zone string, health epsagg.Health) {
		accepted, err := engine.ApplyEvent(epsagg.Event{
			Cluster:  cluster,
			RV:       rv,
			Type:     epsagg.EventUpsert,
			Endpoint: epsagg.Endpoint{Key: key, Address: key + ".svc.local", Region: region, Zone: zone, Weight: 100, Health: health},
		})
		if err != nil {
			fatal(err)
		}
		if !accepted {
			fmt.Printf("  [watermark] discarded stale RV %d for %s/%s\n", rv, cluster, key)
		}
	}

	fmt.Println("== Phase 1: baseline topology slices ==")
	upsert(east, 1, "east-az-a-1", "cn-east", "az-a", epsagg.HealthHealthy)
	upsert(east, 2, "east-az-b-1", "cn-east", "az-b", epsagg.HealthHealthy)
	upsert(west, 1, "west-az-c-1", "cn-west", "az-c", epsagg.HealthHealthy)
	upsert(south, 1, "south-az-d-1", "cn-south", "az-d", epsagg.HealthHealthy)
	// Out-of-order replay from east must be dropped.
	upsert(east, 1, "east-stale-replay", "cn-east", "az-a", epsagg.HealthHealthy)
	printTable("t=0 baseline", engine.Advance(clock.Now()), epsagg.Locality{Region: "cn-east", Zone: "az-a"})

	fmt.Println("== Phase 2: east health storm + Panic Mode cap ==")
	upsert(east, 3, "east-az-a-1", "cn-east", "az-a", epsagg.HealthUnhealthy)
	upsert(east, 4, "east-az-b-1", "cn-east", "az-b", epsagg.HealthUnhealthy)
	for i := 0; i < 8; i++ {
		upsert(east, uint64(5+i), fmt.Sprintf("east-bad-%02d", i), "cn-east", "az-a", epsagg.HealthUnhealthy)
	}
	printTable("t=0 east panic (cap 20%)", engine.Advance(clock.Now()), epsagg.Locality{Region: "cn-east", Zone: "az-a"})

	fmt.Println("== Phase 3: west + south leases expire (2/3 majority lost) ==")
	// Only east keeps heartbeating; drive 5s ticks with east renewals.
	for step := 1; step <= 6; step++ {
		clock.Advance(5 * time.Second)
		if err := engine.Heartbeat(east); err != nil {
			fatal(err)
		}
		if step == 3 || step == 6 {
			label := fmt.Sprintf("t=%ds", step*5)
			if step == 3 {
				label += " stale -> freeze"
			} else {
				label += " expired, still frozen"
			}
			printTable(label, engine.Tick(), epsagg.Locality{Region: "cn-east", Zone: "az-a"})
		} else {
			_ = engine.Tick()
		}
	}

	fmt.Println("== Phase 4: west recovers; only south remains lost ==")
	if err := engine.Heartbeat(west); err != nil { // clock is t=30s
		fatal(err)
	}
	clock.Advance(5 * time.Second)
	printTable("t=35 freeze lifted", engine.Tick(), epsagg.Locality{Region: "cn-east", Zone: "az-a"})

	stats := engine.StatsSnapshot()
	fmt.Printf("== done: received=%d accepted=%d staleRVdiscarded=%d tables=%d ==\n",
		stats.EventsReceived, stats.EventsAccepted, stats.EventsDiscardedRV, stats.TablesBuilt)
}

func printTable(label string, table *epsagg.RouteTable, loc epsagg.Locality) {
	fmt.Printf("\n-- %s (revision=%d, frozen=%v)\n", label, table.Revision, table.Frozen)
	if table.Frozen {
		fmt.Printf("   freeze reason: %s\n", table.FreezeReason)
	}
	for _, status := range table.Panic {
		if status.Active {
			fmt.Printf("   panic: %s healthy=%d/%d threshold=%d%%\n",
				status.Scope, status.Healthy, status.Total, status.ThresholdPercent)
		}
	}
	set := table.Select(loc)
	preferred, ok := set.PreferredTier()
	if ok {
		fmt.Printf("   locality %s/%s preferred tier: %s\n", loc.Region, loc.Zone, preferred)
	}
	for _, entry := range set.Entries {
		flags := ""
		if entry.Route.Stale {
			flags += " STALE"
		}
		if entry.Route.FrozenProtected {
			flags += " PROTECTED"
		}
		if entry.Route.PanicRetained {
			flags += " PANIC-RETAINED"
		}
		if entry.Route.PanicScope != "" && entry.Route.Health == epsagg.HealthDegraded {
			flags += " panic-fallback"
		}
		fmt.Printf("   route %-22s cluster=%-9s %-11s weight=%-3d health=%-9s%s\n",
			entry.Route.Key, entry.Route.Cluster, entry.Tier, entry.Weight, entry.Route.Health, flags)
	}
	for _, ejection := range table.Ejections {
		fmt.Printf("   eject %-22s cluster=%-9s reason=%-15s panic=%v scope=%s\n",
			ejection.Key, ejection.Cluster, ejection.Reason, ejection.Panic, ejection.Scope)
	}
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "eps-sim:", err)
	os.Exit(1)
}
