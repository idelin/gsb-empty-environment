package stream_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-d9fc8b3430/stream"
)

// ExampleOperator demonstrates aligned checkpoints, multi-channel
// watermarks and event-time windowing end to end.
func ExampleOperator() {
	store := stream.NewMemoryCheckpointStore()
	sink := &stream.SliceOutput{}
	op, err := stream.NewOperator(stream.Config{
		Name:            "orders",
		Channels:        []string{"eu", "us"},
		Mode:            stream.AlignedMode,
		WindowSize:      100,
		AllowedLateness: 20,
		IdleTimeout:     5 * time.Second,
		Aggregator:      stream.SumAggregator{},
		Store:           store,
		Clock:           stream.NewManualClock(time.Unix(0, 0)),
		Output:          sink,
	})
	if err != nil {
		panic(err)
	}

	must := func(err error) {
		if err != nil {
			panic(err)
		}
	}
	must(op.PushRecord("eu", stream.Record{Key: "sku", Timestamp: 10, Value: 3}))
	must(op.PushRecord("us", stream.Record{Key: "sku", Timestamp: 20, Value: 4}))

	// Checkpoint 1: both channels must reach barrier 1 before it broadcasts.
	must(op.PushBarrier("eu", 1))
	must(op.PushBarrier("us", 1))

	// Watermark 100 on every channel fires window [0,100) with sum 7.
	must(op.PushWatermark("eu", 100))
	must(op.PushWatermark("us", 100))

	for _, entry := range sink.Entries() {
		switch entry.Kind {
		case stream.LogBarrier:
			fmt.Printf("barrier %d\n", entry.BarrierID)
		case stream.LogWindow:
			fmt.Printf("window %s [%d,%d) = %v\n",
				entry.Window.Key, entry.Window.Window.Start,
				entry.Window.Window.End, entry.Window.Value)
		}
	}
	// Output:
	// barrier 1
	// window sku [0,100) = 7
}
