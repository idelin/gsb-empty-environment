package tailsampling_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-c07fc8b6e7/tailsampling"
)

func ExampleProcessor() {
	clock := tailsampling.NewVirtualClock(time.Unix(1_700_000_000, 0))
	var retained, late int
	sink := tailsampling.SinkFuncs{
		OnTrace:    func(*tailsampling.Trace, tailsampling.Decision) { retained++ },
		OnLateSpan: func(*tailsampling.Span, tailsampling.Decision) { late++ },
	}

	slow := tailsampling.NewLatencyPolicy("slow", 100*time.Millisecond)
	health, err := tailsampling.NewStringAttributePolicy("drop-health", "http.path",
		tailsampling.WithExactValues("/healthz"), tailsampling.WithInvertMatch())
	if err != nil {
		panic(err)
	}

	processor, err := tailsampling.NewProcessor(tailsampling.Config{
		Policies:            []tailsampling.Policy{slow, health},
		DecisionWait:        30 * time.Second,
		NumTraces:           1000,
		SampledCacheSize:    100,
		NonSampledCacheSize: 100,
		Clock:               clock,
		Sink:                sink,
	})
	if err != nil {
		panic(err)
	}

	traceID, err := tailsampling.ParseTraceID("0af7651916cd43dd8448eb211c80319c")
	if err != nil {
		panic(err)
	}
	start := clock.Now()
	span := &tailsampling.Span{
		TraceID:    traceID,
		StartTime:  start,
		EndTime:    start.Add(500 * time.Millisecond),
		StatusCode: tailsampling.StatusOK,
		Attributes: tailsampling.Attrs{"http.path": "/checkout"},
	}
	if err := processor.AddSpan(span); err != nil {
		panic(err)
	}

	clock.Advance(31 * time.Second)
	processor.Tick()

	lateSpan := &tailsampling.Span{
		TraceID:    traceID,
		StartTime:  start.Add(600 * time.Millisecond),
		EndTime:    start.Add(700 * time.Millisecond),
		StatusCode: tailsampling.StatusOK,
	}
	if err := processor.AddSpan(lateSpan); err != nil {
		panic(err)
	}

	stats := processor.Stats()
	fmt.Println("retained:", retained)
	fmt.Println("late:", late)
	fmt.Println("pending:", stats.Pending)
	fmt.Println("late sampled:", stats.LateSpansSampled)
	// Output:
	// retained: 1
	// late: 1
	// pending: 0
	// late sampled: 1
}
