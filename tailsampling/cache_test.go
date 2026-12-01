package tailsampling

import (
	"fmt"
	"testing"
	"time"
)

func cacheDecision(id string, sampled bool, at time.Time) Decision {
	return Decision{TraceID: id, Sampled: sampled, Reason: ReasonHashRatio, DecidedAt: at}
}

// TestDecisionCacheCapacityAndTTL verifies fixed-capacity FIFO eviction and
// TTL expiry with a virtual clock.
func TestDecisionCacheCapacityAndTTL(t *testing.T) {
	clock := NewFakeClock(testBase)
	cache := NewDecisionCache(3, time.Second, clock)

	cache.Put(cacheDecision("a", true, clock.Now()))
	cache.Put(cacheDecision("b", false, clock.Now()))
	cache.Put(cacheDecision("c", true, clock.Now()))
	if _, ok := cache.Get("a"); !ok {
		t.Fatal("a should be cached")
	}

	// Fourth insert evicts the oldest entry (a; Get does not reorder FIFO).
	cache.Put(cacheDecision("d", true, clock.Now()))
	if _, ok := cache.Get("a"); ok {
		t.Fatal("a should have been evicted by fixed capacity")
	}
	for _, id := range []string{"b", "c", "d"} {
		if _, ok := cache.Get(id); !ok {
			t.Fatalf("%s should still be cached", id)
		}
	}
	if stats := cache.Stats(); stats.Capacity != 3 || stats.Evictions != 1 {
		t.Fatalf("cache stats after capacity insert: %+v", stats)
	}

	// Past the TTL all entries expire lazily/eagerly.
	clock.Advance(1001 * time.Millisecond)
	if _, ok := cache.Get("b"); ok {
		t.Fatal("b should be expired after TTL")
	}
	if removed := cache.PurgeExpired(clock.Now()); removed != 2 {
		t.Fatalf("PurgeExpired removed %d, want 2 (c and d)", removed)
	}
	if cache.Len() != 0 {
		t.Fatalf("cache Len=%d want 0", cache.Len())
	}
	stats := cache.Stats()
	if stats.Expirations != 3 { // b via Get + c,d via Purge
		t.Fatalf("Expirations=%d want 3", stats.Expirations)
	}
}

// TestLateSpanDecisionConsistency is the core late-arrival guarantee: after a
// verdict is cached, later spans for a kept trace are transparently forwarded
// and later spans for a dropped trace are discarded; the trace is decided
// exactly once and the verdict never flips.
func TestLateSpanDecisionConsistency(t *testing.T) {
	clock := NewFakeClock(testBase)
	cfg := Config{
		DecisionWait:  time.Second,
		SamplingRatio: 0, // drop-me misses the hash; keep-me is forced by error
		SampleErrors:  true,
	}
	eng, rec := newTestEngine(t, clock, cfg)
	t0 := clock.Now()

	eng.Ingest(makeSpan("drop-me", "d1", "", t0, t0.Add(time.Millisecond), StatusOK, nil))
	eng.Ingest(makeSpan("keep-me", "k1", "", t0, t0.Add(time.Millisecond), StatusError, nil))

	clock.Advance(time.Second)
	if decided := eng.ProcessDue(clock.Now()); decided != 2 {
		t.Fatalf("decided=%d want 2", decided)
	}
	dropDecision, ok := rec.DecisionFor("drop-me")
	if !ok || dropDecision.Sampled {
		t.Fatalf("drop-me should be dropped, got %+v ok=%v", dropDecision, ok)
	}
	keepDecision, ok := rec.DecisionFor("keep-me")
	if !ok || !keepDecision.Sampled || keepDecision.Reason != ReasonError {
		t.Fatalf("keep-me should be kept by error rule, got %+v ok=%v", keepDecision, ok)
	}

	lateAt := t0.Add(2 * time.Second)

	// Late span for the dropped trace -- even one carrying an error -- must be
	// discarded without re-evaluation.
	result := eng.Ingest(makeSpan("drop-me", "d-late", "d1", lateAt, lateAt.Add(time.Second), StatusError, nil))
	if result.Outcome != OutcomeLateDropped {
		t.Fatalf("late drop outcome=%v want OutcomeLateDropped", result.Outcome)
	}

	// Two late spans for the kept trace (one even reports error) must pass
	// through transparently.
	for _, spanID := range []string{"k-late-1", "k-late-2"} {
		result = eng.Ingest(makeSpan("keep-me", spanID, "k1", lateAt, lateAt.Add(time.Second), StatusOK, nil))
		if result.Outcome != OutcomeLateKept {
			t.Fatalf("late keep %s outcome=%v want OutcomeLateKept", spanID, result.Outcome)
		}
	}
	result = eng.Ingest(makeSpan("keep-me", "k-late-error", "k1", lateAt, lateAt.Add(time.Second), StatusError, nil))
	if result.Outcome != OutcomeLateKept {
		t.Fatalf("late error span on kept trace must still pass through, got %v", result.Outcome)
	}

	// Exactly one decision per TraceID.
	if rec.DecisionCount() != 2 {
		t.Fatalf("decisions=%d want 2 (no re-decision of late traces)", rec.DecisionCount())
	}
	if dropCount := countDecisions(rec, "drop-me"); dropCount != 1 {
		t.Fatalf("drop-me decided %d times, want exactly 1", dropCount)
	}
	if keepCount := countDecisions(rec, "keep-me"); keepCount != 1 {
		t.Fatalf("keep-me decided %d times, want exactly 1", keepCount)
	}

	// Dropped trace emits nothing; kept trace emits its initial span plus 3
	// late spans, each exactly once.
	if spans := rec.SpansFor("drop-me"); len(spans) != 0 {
		t.Fatalf("dropped trace emitted %d spans, want 0", len(spans))
	}
	if spans := rec.SpansFor("keep-me"); len(spans) != 4 {
		t.Fatalf("kept trace emitted %d spans, want 4 (1 initial + 3 late)", len(spans))
	}

	stats := eng.Stats()
	if stats.LateSpansDiscarded != 1 || stats.LateSpansForwarded != 3 {
		t.Fatalf("late counters wrong: forwarded=%d discarded=%d", stats.LateSpansForwarded, stats.LateSpansDiscarded)
	}
	if stats.SpansReceived != 6 {
		t.Fatalf("SpansReceived=%d want 6", stats.SpansReceived)
	}
	if stats.SpansBuffered != 2 {
		t.Fatalf("SpansBuffered=%d want 2 (only initial spans aggregated)", stats.SpansBuffered)
	}

	// The engine decision cache returns the same verdict the sink recorded.
	if cached, ok := eng.DecisionFor("drop-me"); !ok || cached.Sampled != dropDecision.Sampled ||
		cached.Reason != dropDecision.Reason {
		t.Fatalf("cached drop decision inconsistent: %+v ok=%v", cached, ok)
	}
	if cached, ok := eng.DecisionFor("keep-me"); !ok || cached.Sampled != keepDecision.Sampled ||
		cached.Reason != keepDecision.Reason {
		t.Fatalf("cached keep decision inconsistent: %+v ok=%v", cached, ok)
	}
}

// TestLateSpansDoNotDuplicateRateBilling verifies that rate tokens are
// consumed exactly once per decided trace; late passthrough spans never touch
// the bucket or produce extra decisions.
func TestLateSpansDoNotDuplicateRateBilling(t *testing.T) {
	clock := NewFakeClock(testBase)
	cfg := Config{
		DecisionWait:  time.Second,
		SamplingRatio: 1,
		SampleErrors:  false,
		RateLimit:     RateLimitConfig{TracesPerSecond: 10, Burst: 10},
	}
	eng, rec := newTestEngine(t, clock, cfg)
	t0 := clock.Now()

	eng.Ingest(makeSpan("bill-trace", "b1", "", t0, t0.Add(time.Millisecond), StatusOK, nil))
	clock.Advance(time.Second)
	eng.ProcessDue(clock.Now())

	for i := 0; i < 5; i++ {
		result := eng.Ingest(makeSpan("bill-trace", fmt.Sprintf("late-%d", i), "b1",
			t0.Add(2*time.Second), t0.Add(3*time.Second), StatusOK, nil))
		if result.Outcome != OutcomeLateKept {
			t.Fatalf("late span %d outcome=%v", i, result.Outcome)
		}
	}

	granted, denied, consumed := eng.RateLimiter().Counters()
	if granted != 1 || denied != 0 || consumed != 1 {
		t.Fatalf("bucket billing g=%d d=%d consumed=%v, want g=1 d=0 consumed=1", granted, denied, consumed)
	}
	if rec.DecisionCount() != 1 {
		t.Fatalf("decision count=%d want 1", rec.DecisionCount())
	}
	if spans := rec.SpansFor("bill-trace"); len(spans) != 6 {
		t.Fatalf("emitted spans=%d want 6 (1 decision batch + 5 late)", len(spans))
	}
}

func countDecisions(rec *Recorder, traceID string) int {
	count := 0
	for _, d := range rec.Decisions() {
		if d.TraceID == traceID {
			count++
		}
	}
	return count
}
