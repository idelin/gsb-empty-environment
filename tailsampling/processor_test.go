package tailsampling

import (
	"testing"
	"time"
)

func newTestProcessor(t *testing.T, policies []Policy, sink Sink) (*Processor, *VirtualClock) {
	t.Helper()
	config := testConfig(policies, sink)
	processor, err := NewProcessor(config)
	if err != nil {
		t.Fatal(err)
	}
	return processor, config.Clock.(*VirtualClock)
}

func TestInvertNotSampledVetoesHighLatencySampled(t *testing.T) {
	sink := &recordingSink{}
	latency := NewLatencyPolicy("slow", 100*time.Millisecond)
	healthAttr, err := NewStringAttributePolicy("health-attr", "http.path",
		WithExactValues("/healthz"), WithInvertMatch())
	if err != nil {
		t.Fatal(err)
	}
	processor, clock := newTestProcessor(t, []Policy{latency, healthAttr}, sink)

	start := clock.Now()
	id := mustTraceID("90000000000000000000000000000001")
	span := makeSpan(id, start, start.Add(500*time.Millisecond), StatusOK,
		Attrs{"http.path": "/healthz"})
	if err := processor.AddSpan(span); err != nil {
		t.Fatal(err)
	}

	clock.Advance(31 * time.Second)
	if decided := processor.Tick(); decided != 1 {
		t.Fatalf("decided %d traces, want 1", decided)
	}

	if len(sink.traces) != 0 {
		t.Fatalf("vetoed trace was retained: %+v", sink.traces)
	}
	stats := processor.Stats()
	if stats.DecidedTraces != 1 || stats.NonSampledCacheLen != 1 {
		t.Fatalf("unexpected stats after veto: %+v", stats)
	}

	// A slow non-health trace still wins under the same top-level policies.
	otherID := mustTraceID("90000000000000000000000000000002")
	other := makeSpan(otherID, start, start.Add(500*time.Millisecond), StatusOK,
		Attrs{"http.path": "/checkout"})
	if err := processor.AddSpan(other); err != nil {
		t.Fatal(err)
	}
	clock.Advance(31 * time.Second)
	processor.Tick()
	if len(sink.traces) != 1 || sink.traces[0].decision != Sampled {
		t.Fatalf("slow trace decision = %+v, want one Sampled trace", sink.traces)
	}
}

func TestLateSpanUsesDecisionCache(t *testing.T) {
	sampledSink := &recordingSink{}
	prob, err := NewProbabilisticPolicy("always", 100)
	if err != nil {
		t.Fatal(err)
	}
	sampledProcessor, clock := newTestProcessor(t, []Policy{prob}, sampledSink)

	start := clock.Now()
	id := mustTraceID("a0000000000000000000000000000001")
	if err := sampledProcessor.AddSpan(makeSpan(id, start, start.Add(time.Second), StatusOK, nil)); err != nil {
		t.Fatal(err)
	}
	clock.Advance(31 * time.Second)
	sampledProcessor.Tick()

	if _, ok := sampledProcessor.PendingTrace(id); ok {
		t.Fatal("trace should be removed from the pending pool after decision")
	}
	late := makeSpan(id, start.Add(2*time.Second), start.Add(3*time.Second), StatusOK, Attrs{"late": "yes"})
	if err := sampledProcessor.AddSpan(late); err != nil {
		t.Fatal(err)
	}
	if sampledSink.lateSpanCount() != 1 {
		t.Fatalf("late sampled spans = %d, want 1", sampledSink.lateSpanCount())
	}
	if _, ok := sampledProcessor.PendingTrace(id); ok {
		t.Fatal("late span must not create an isolated half trace")
	}

	// Dropped decisions live in the independent non-sampled cache.
	dropSink := &recordingSink{}
	never, _ := NewProbabilisticPolicy("never", 0)
	dropProcessor, dropClock := newTestProcessor(t, []Policy{never}, dropSink)
	dropStart := dropClock.Now()
	dropID := mustTraceID("a0000000000000000000000000000002")
	if err := dropProcessor.AddSpan(makeSpan(dropID, dropStart, dropStart.Add(time.Second), StatusOK, nil)); err != nil {
		t.Fatal(err)
	}
	dropClock.Advance(31 * time.Second)
	dropProcessor.Tick()
	if err := dropProcessor.AddSpan(makeSpan(dropID, dropStart, dropStart.Add(time.Second), StatusOK, nil)); err != nil {
		t.Fatal(err)
	}
	if dropSink.lateSpanCount() != 0 || len(dropSink.traces) != 0 {
		t.Fatal("dropped late span must not reach the sink")
	}
	stats := dropProcessor.Stats()
	if stats.LateSpansDropped != 1 || stats.NonSampledCacheLen != 1 || stats.SampledCacheLen != 0 {
		t.Fatalf("unexpected drop stats: %+v", stats)
	}
}

func TestDecisionCachesHaveIndependentCapacities(t *testing.T) {
	sink := &recordingSink{}
	prob, err := NewProbabilisticPolicy("always", 100)
	if err != nil {
		t.Fatal(err)
	}
	processor, clock := newTestProcessor(t, []Policy{prob}, sink)

	// Sampled cache capacity is 2: fill it and confirm LRU eviction.
	for i := 1; i <= 3; i++ {
		id := mustTraceID(traceIDHex(i))
		start := clock.Now()
		if err := processor.AddSpan(makeSpan(id, start, start.Add(time.Second), StatusOK, nil)); err != nil {
			t.Fatal(err)
		}
	}
	clock.Advance(31 * time.Second)
	processor.Tick()
	stats := processor.Stats()
	if stats.SampledCacheLen != 2 {
		t.Fatalf("sampled cache len = %d, want 2", stats.SampledCacheLen)
	}

	never, _ := NewProbabilisticPolicy("never", 0)
	dropProcessor, dropClock := newTestProcessor(t, []Policy{never}, sink)
	for i := 1; i <= 3; i++ {
		id := mustTraceID(traceIDHex(i + 100))
		start := dropClock.Now()
		if err := dropProcessor.AddSpan(makeSpan(id, start, start.Add(time.Second), StatusOK, nil)); err != nil {
			t.Fatal(err)
		}
	}
	dropClock.Advance(31 * time.Second)
	dropProcessor.Tick()
	if stats := dropProcessor.Stats(); stats.NonSampledCacheLen != 2 {
		t.Fatalf("non-sampled cache len = %d, want 2", stats.NonSampledCacheLen)
	}
}

func TestNumTracesFullDecidesOldestImmediately(t *testing.T) {
	sink := &recordingSink{}
	latency := NewLatencyPolicy("slow", 10*time.Second)
	processor, clock := newTestProcessor(t, []Policy{latency}, sink)

	start := clock.Now()
	// Capacity is 4; the fifth new trace must force an immediate decision.
	for i := 1; i <= 5; i++ {
		id := mustTraceID(traceIDHex(i))
		spanStart := start.Add(time.Duration(i) * time.Second)
		span := makeSpan(id, spanStart, spanStart.Add(time.Millisecond), StatusOK, nil)
		if err := processor.AddSpan(span); err != nil {
			t.Fatal(err)
		}
		clock.Advance(time.Second)
	}

	stats := processor.Stats()
	if stats.Pending != 4 {
		t.Fatalf("pending = %d, want capacity 4", stats.Pending)
	}
	if stats.EvictedPendingTraces != 1 || stats.DecidedTraces != 1 {
		t.Fatalf("expected one immediate eviction decision, got %+v", stats)
	}

	// The evicted trace was fast, so it lands in the non-sampled cache and
	// a late span is consistently dropped without reopening the trace.
	firstID := mustTraceID(traceIDHex(1))
	if err := processor.AddSpan(makeSpan(firstID, start, start.Add(time.Second), StatusOK, nil)); err != nil {
		t.Fatal(err)
	}
	if _, ok := processor.PendingTrace(firstID); ok {
		t.Fatal("evicted trace must not be reopened by a late span")
	}
	if sink.lateSpanCount() != 0 {
		t.Fatal("evicted fast trace late span should be dropped")
	}
}

func TestNumTracesEvictionRetainsSlowTraceImmediately(t *testing.T) {
	sink := &recordingSink{}
	latency := NewLatencyPolicy("slow", 10*time.Second)
	processor, clock := newTestProcessor(t, []Policy{latency}, sink)

	start := clock.Now()
	slowID := mustTraceID(traceIDHex(1))
	// The oldest trace is slow and must be retained when evicted, not lost.
	if err := processor.AddSpan(makeSpan(slowID, start, start.Add(20*time.Second), StatusError, nil)); err != nil {
		t.Fatal(err)
	}
	clock.Advance(time.Second)

	for i := 2; i <= 5; i++ {
		id := mustTraceID(traceIDHex(i))
		s := clock.Now()
		if err := processor.AddSpan(makeSpan(id, s, s.Add(time.Millisecond), StatusOK, nil)); err != nil {
			t.Fatal(err)
		}
		clock.Advance(time.Second)
	}

	if len(sink.traces) != 1 {
		t.Fatalf("evicted retained traces = %d, want 1", len(sink.traces))
	}
	if sink.traces[0].trace.ID != slowID || !sink.traces[0].decision.Sampled() {
		t.Fatalf("eviction decision = %+v, want slowID Sampled", sink.traces[0])
	}
	// Its retained decision now governs late spans via the sampled cache.
	if err := processor.AddSpan(makeSpan(slowID, start, start.Add(time.Second), StatusOK, nil)); err != nil {
		t.Fatal(err)
	}
	if sink.lateSpanCount() != 1 {
		t.Fatalf("late spans after eviction = %d, want 1", sink.lateSpanCount())
	}
}

func TestTickBatchesOnlyDueTraces(t *testing.T) {
	sink := &recordingSink{}
	prob, err := NewProbabilisticPolicy("always", 100)
	if err != nil {
		t.Fatal(err)
	}
	processor, clock := newTestProcessor(t, []Policy{prob}, sink)
	start := clock.Now()

	first := mustTraceID(traceIDHex(1))
	second := mustTraceID(traceIDHex(2))
	if err := processor.AddSpan(makeSpan(first, start, start.Add(time.Second), StatusOK, nil)); err != nil {
		t.Fatal(err)
	}
	clock.Advance(10 * time.Second)
	if err := processor.AddSpan(makeSpan(second, clock.Now(), clock.Now().Add(time.Second), StatusOK, nil)); err != nil {
		t.Fatal(err)
	}

	clock.Advance(25 * time.Second)
	if decided := processor.Tick(); decided != 1 {
		t.Fatalf("tick decided %d, want only the due trace", decided)
	}
	if processor.Stats().Pending != 1 {
		t.Fatal("younger trace must remain pending")
	}

	clock.Advance(10 * time.Second)
	if decided := processor.Tick(); decided != 1 {
		t.Fatalf("second tick decided %d, want 1", decided)
	}
	if len(sink.traces) != 2 {
		t.Fatalf("retained traces = %d, want 2", len(sink.traces))
	}
}

func TestFlushAndInvalidInputs(t *testing.T) {
	sink := &recordingSink{}
	prob, _ := NewProbabilisticPolicy("always", 100)
	processor, clock := newTestProcessor(t, []Policy{prob}, sink)
	start := clock.Now()
	for i := 1; i <= 3; i++ {
		id := mustTraceID(traceIDHex(i))
		if err := processor.AddSpan(makeSpan(id, start, start.Add(time.Second), StatusOK, nil)); err != nil {
			t.Fatal(err)
		}
	}
	if flushed := processor.Flush(); flushed != 3 {
		t.Fatalf("flush = %d, want 3", flushed)
	}
	if processor.Stats().Pending != 0 {
		t.Fatal("flush should empty the pending pool")
	}

	if err := processor.AddSpan(nil); err == nil {
		t.Fatal("expected nil span error")
	}
	zeroID := TraceID{}
	if err := processor.AddSpan(makeSpan(zeroID, start, start.Add(time.Second), StatusOK, nil)); err == nil {
		t.Fatal("expected invalid trace id error")
	}
	if _, err := NewProcessor(Config{Policies: nil, DecisionWait: time.Second}); err == nil {
		t.Fatal("expected empty policies error")
	}
	if _, err := NewProcessor(Config{Policies: []Policy{prob}, DecisionWait: 0}); err == nil {
		t.Fatal("expected positive decision wait error")
	}
}
