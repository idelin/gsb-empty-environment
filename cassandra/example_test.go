package cassandra_test

import (
	"context"
	"fmt"
	"time"

	"prescreen.local/ps-6992ade046/cassandra"
)

func Example() {
	topology, err := cassandra.NewTopology([]cassandra.Node{
		{Address: "dc1-a", DC: "dc1", Rack: "r1"},
		{Address: "dc1-b", DC: "dc1", Rack: "r2"},
		{Address: "dc2-a", DC: "dc2", Rack: "r1"},
		{Address: "dc2-b", DC: "dc2", Rack: "r2"},
	})
	if err != nil {
		panic(err)
	}
	addresses := make([]string, 0, 4)
	for _, node := range topology.Nodes() {
		addresses = append(addresses, node.Address)
	}

	clock := cassandra.NewFakeClock(time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC))
	transport := cassandra.NewTransport(clock, addresses)
	hints := cassandra.NewHintManager(clock, 3*time.Hour, 10*time.Hour, 0)
	coordinator, err := cassandra.NewCoordinator(cassandra.Config{
		Topology:     topology,
		RF:           map[string]int{"dc1": 2, "dc2": 2},
		LocalDC:      "dc1",
		Transport:    transport,
		Hints:        hints,
		ReadTimeout:  time.Second,
		WriteTimeout: time.Second,
		Clock:        clock,
	})
	if err != nil {
		panic(err)
	}

	ctx := context.Background()
	mutation := cassandra.Mutation{Key: "user-1", Cells: map[string]cassandra.Cell{
		"email": {Timestamp: 100, Value: []byte("a@example.com")},
	}}
	if _, err := coordinator.Write(ctx, cassandra.EACH_QUORUM, mutation); err != nil {
		panic(err)
	}

	result, err := coordinator.Read(ctx, cassandra.LOCAL_QUORUM, "user-1")
	if err != nil {
		panic(err)
	}
	fmt.Printf("email=%s mismatch=%t\n", result.Row["email"].Value, result.DigestMismatch)

	// Take one replica down, write at quorum, then recover it: the hint is
	// replayed through idempotent LWW merge.
	coordinator.MarkNodeDown("dc2-b")
	update := cassandra.Mutation{Key: "user-1", Cells: map[string]cassandra.Cell{
		"email": {Timestamp: 200, Value: []byte("b@example.com")},
	}}
	if _, err := coordinator.Write(ctx, cassandra.LOCAL_QUORUM, update); err != nil {
		panic(err)
	}
	clock.Advance(time.Minute)
	replay, err := coordinator.MarkNodeUp(ctx, "dc2-b")
	if err != nil {
		panic(err)
	}
	fmt.Printf("replayed=%d skipped=%d\n", replay.Replayed, replay.SkippedExpired)

	// Output:
	// email=a@example.com mismatch=false
	// replayed=1 skipped=0
}
