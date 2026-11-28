package tailsampling

import (
	"sync"
	"testing"
	"time"
)

func TestProcessorConcurrentAccess(t *testing.T) {
	sink := &recordingSink{}
	prob, err := NewProbabilisticPolicy("half", 50)
	if err != nil {
		t.Fatal(err)
	}
	config := testConfig([]Policy{prob}, sink)
	config.NumTraces = 64
	config.SampledCacheSize = 32
	config.NonSampledCacheSize = 32
	processor, err := NewProcessor(config)
	if err != nil {
		t.Fatal(err)
	}
	clock := config.Clock.(*VirtualClock)
	start := clock.Now()

	const writers = 8
	const perWriter = 100
	var wg sync.WaitGroup
	for worker := 0; worker < writers; worker++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			for i := 0; i < perWriter; i++ {
				id := mustTraceID(traceIDHex(worker*perWriter + i + 1))
				span := makeSpan(id, start, start.Add(time.Millisecond), StatusOK, nil)
				_ = processor.AddSpan(span)
			}
		}(worker)
	}

	for i := 0; i < 5; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			processor.Tick()
			_ = processor.Stats()
		}()
	}
	wg.Wait()

	clock.Advance(31 * time.Second)
	processor.Flush()
	stats := processor.Stats()
	want := writers * perWriter
	if stats.DecidedTraces != int64(want) {
		t.Fatalf("decided = %d, want %d (stats %+v)", stats.DecidedTraces, want, stats)
	}
	if stats.Pending != 0 {
		t.Fatalf("pending after flush = %d, want 0", stats.Pending)
	}
}
