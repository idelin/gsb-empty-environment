package tailsampling_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-e12bd2cb71/tailsampling"
)

// ExampleEngine_virtualClock shows a deterministic virtual-clock workflow:
// build an engine with a Recorder sink, feed out-of-order spans, advance the
// fake clock past decisionWait and run one scan.
func ExampleEngine_virtualClock() {
	clock := tailsampling.NewFakeClock(time.Unix(1700000000, 0))
	recorder := tailsampling.NewRecorder()

	cfg := tailsampling.DefaultConfig()
	cfg.Clock = clock
	cfg.DecisionWait = 10 * time.Millisecond
	cfg.SamplingRatio = 0 // only the error rule keeps this trace
	cfg.Sink = recorder

	engine, err := tailsampling.NewEngine(cfg)
	if err != nil {
		panic(err)
	}

	base := clock.Now()
	// Child span arrives first; the error root span arrives second.
	engine.Ingest(tailsampling.Span{
		TraceID: "trace-1", SpanID: "child", ParentSpanID: "root",
		StartTime: base, EndTime: base.Add(5 * time.Millisecond),
		Status: tailsampling.StatusOK,
	})
	engine.Ingest(tailsampling.Span{
		TraceID: "trace-1", SpanID: "root",
		StartTime: base, EndTime: base.Add(10 * time.Millisecond),
		Status: tailsampling.StatusError,
	})

	clock.Advance(10 * time.Millisecond)
	engine.ProcessDue(clock.Now())

	decision, ok := recorder.DecisionFor("trace-1")
	fmt.Println(ok, decision.Sampled, decision.Reason, len(recorder.SpansFor("trace-1")))
	// Output: true true error_status 2
}

// ExampleTokenBucket shows direct token-conservation-style quota use.
func ExampleTokenBucket() {
	clock := tailsampling.NewFakeClock(time.Unix(1700000000, 0))
	bucket := tailsampling.NewTokenBucket(10, 10, clock)

	allowed := 0
	now := clock.Now()
	for i := 0; i < 12; i++ {
		if bucket.Allow(now) {
			allowed++
		}
	}
	fmt.Println(allowed)
	// Output: 10
}
