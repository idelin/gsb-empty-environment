package epsagg_test

import (
	"fmt"
	"runtime"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-3587eb7d71/epsagg"
)

// TestEngineConcurrentStreams is a race-detector smoke test for the async
// multi-cluster ingestion path: many cluster streams apply events and
// heartbeats while a driver repeatedly rebuilds tables.
func TestEngineConcurrentStreams(t *testing.T) {
	engine := epsagg.NewEngine(epsagg.Config{}) // system clock
	const clusterCount = 8
	for i := 0; i < clusterCount; i++ {
		engine.RegisterCluster(epsagg.ClusterID(fmt.Sprintf("c%d", i)))
	}

	var writers sync.WaitGroup
	for i := 0; i < clusterCount; i++ {
		writers.Add(1)
		go func(index int) {
			defer writers.Done()
			cluster := epsagg.ClusterID(fmt.Sprintf("c%d", index))
			for rv := uint64(1); rv <= 40; rv++ {
				_, err := engine.ApplyEvent(epsagg.Event{
					Cluster: cluster,
					RV:      rv,
					Type:    epsagg.EventUpsert,
					Endpoint: epsagg.Endpoint{
						Key:    fmt.Sprintf("ep-%d", rv%4),
						Region: "r",
						Zone:   "z",
						Health: epsagg.HealthHealthy,
					},
				})
				if err != nil {
					t.Errorf("apply c%d rv%d: %v", index, rv, err)
					return
				}
				if err := engine.Heartbeat(cluster); err != nil {
					t.Errorf("heartbeat c%d: %v", index, err)
					return
				}
			}
		}(i)
	}

	stopDriver := make(chan struct{})
	driverDone := make(chan struct{})
	go func() {
		defer close(driverDone)
		for {
			select {
			case <-stopDriver:
				return
			default:
				_ = engine.Advance(time.Now())
				runtime.Gosched()
			}
		}
	}()

	writers.Wait()
	close(stopDriver)
	<-driverDone

	// Final build after every stream write has landed.
	table := engine.Advance(time.Now())
	if table == nil {
		t.Fatal("no table built")
	}
	stats := engine.StatsSnapshot()
	if stats.EventsReceived != clusterCount*40 {
		t.Errorf("EventsReceived=%d want %d", stats.EventsReceived, clusterCount*40)
	}
	if stats.EventsDiscardedRV != 0 {
		t.Errorf("monotonic per-cluster stream should not discard events, got %d", stats.EventsDiscardedRV)
	}
	if len(table.Routes) == 0 {
		t.Error("expected aggregated routes from concurrent streams")
	}
}
