package tailsampling

import (
	"errors"
	"fmt"
	"testing"
	"time"
)

var testBase = time.Unix(1700000000, 0).UTC()

func makeSpan(traceID, spanID, parentID string, start, end time.Time, status StatusCode, attrs map[string]any) Span {
	return Span{
		TraceID:      traceID,
		SpanID:       spanID,
		ParentSpanID: parentID,
		Name:         "op-" + spanID,
		StartTime:    start,
		EndTime:      end,
		Status:       status,
		Attributes:   attrs,
	}
}

func newTestEngine(t *testing.T, clock Clock, cfg Config) (*Engine, *Recorder) {
	t.Helper()
	rec := NewRecorder()
	cfg.Clock = clock
	if cfg.Sink == nil {
		cfg.Sink = rec
	}
	if cfg.DecisionCacheSize == 0 {
		cfg.DecisionCacheSize = 1024
	}
	if cfg.DecisionCacheTTL == 0 {
		cfg.DecisionCacheTTL = time.Hour
	}
	eng, err := NewEngine(cfg)
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	return eng, rec
}

// TestOutOfOrderReassemblyAndWaitWindow verifies that parent/child spans
// arriving in shuffled order are grouped by TraceID, that nothing is decided
// before decisionWait elapses, and that an error-status trace is kept with all
// its spans emitted once.
func TestOutOfOrderReassemblyAndWaitWindow(t *testing.T) {
	clock := NewFakeClock(testBase)
	cfg := Config{
		DecisionWait:  100 * time.Millisecond,
		SamplingRatio: 0, // only mandatory rules fire in this test
		SampleErrors:  true,
	}
	eng, rec := newTestEngine(t, clock, cfg)
	t0 := clock.Now()

	// Child spans arrive before the root/parent span (out of order).
	eng.Ingest(makeSpan("err-trace", "child-1", "parent-1",
		t0.Add(10*time.Millisecond), t0.Add(90*time.Millisecond), StatusUnset, map[string]any{"k": "v"}))
	eng.Ingest(makeSpan("err-trace", "child-2", "parent-1",
		t0.Add(20*time.Millisecond), t0.Add(40*time.Millisecond), StatusOK, nil))
	eng.Ingest(makeSpan("err-trace", "parent-1", "",
		t0, t0.Add(100*time.Millisecond), StatusError, map[string]any{"service.name": "pay"}))

	if decided := eng.ProcessDue(clock.Now()); decided != 0 {
		t.Fatalf("expected 0 due traces before wait, got %d", decided)
	}
	if rec.DecisionCount() != 0 || rec.SpanCount() != 0 {
		t.Fatalf("no output expected before wait, decisions=%d spans=%d", rec.DecisionCount(), rec.SpanCount())
	}

	clock.Advance(100 * time.Millisecond) // exactly at the deadline
	if decided := eng.ProcessDue(clock.Now()); decided != 1 {
		t.Fatalf("expected 1 due trace at deadline, got %d", decided)
	}

	decision, ok := rec.DecisionFor("err-trace")
	if !ok {
		t.Fatal("missing decision for err-trace")
	}
	if !decision.Sampled || decision.Reason != ReasonError || decision.Trigger != TriggerDecisionWait {
		t.Fatalf("unexpected decision: %+v", decision)
	}

	spans := rec.SpansFor("err-trace")
	if len(spans) != 3 {
		t.Fatalf("expected 3 reassembled spans, got %d", len(spans))
	}
	seen := make(map[string]bool, len(spans))
	for _, span := range spans {
		seen[span.SpanID] = true
		if span.TraceID != "err-trace" {
			t.Errorf("span %s has wrong TraceID %q", span.SpanID, span.TraceID)
		}
	}
	for _, want := range []string{"parent-1", "child-1", "child-2"} {
		if !seen[want] {
			t.Errorf("reassembled trace missing span %s", want)
		}
	}

	stats := eng.Stats()
	if stats.TracesStarted != 1 || stats.TracesDecided != 1 || stats.TracesKept != 1 ||
		stats.TracesDropped != 0 || stats.ActiveTraces != 0 || stats.ActiveBytes != 0 {
		t.Fatalf("unexpected final stats: %+v", stats)
	}
	if stats.SpansReceived != 3 || stats.SpansBuffered != 3 {
		t.Fatalf("span accounting wrong: %+v", stats)
	}
}

// TestCompositePolicyRules exercises latency threshold, split attribute
// combination matching and the hash-ratio miss path in one scan.
func TestCompositePolicyRules(t *testing.T) {
	clock := NewFakeClock(testBase)
	cfg := Config{
		DecisionWait:         time.Second,
		SamplingRatio:        0,
		SampleErrors:         false,
		P99DurationThreshold: 500 * time.Millisecond,
		AttributeRules: []AttributeRule{
			{Name: "payment-500", All: map[string]any{"service.name": "payment", "http.status_code": 500}},
		},
	}
	eng, rec := newTestEngine(t, clock, cfg)
	t0 := clock.Now()

	// Slow trace: 800ms end-to-end.
	eng.Ingest(makeSpan("slow", "s1", "", t0, t0.Add(800*time.Millisecond), StatusOK, nil))

	// Attribute combination arrives split across two spans (union matching).
	eng.Ingest(makeSpan("attr", "a1", "", t0, t0.Add(10*time.Millisecond), StatusOK,
		map[string]any{"service.name": "payment"}))
	eng.Ingest(makeSpan("attr", "a2", "a1", t0.Add(time.Millisecond), t0.Add(20*time.Millisecond), StatusOK,
		map[string]any{"http.status_code": 500}))

	// Unremarkable trace with ratio 0 -> deterministic miss -> drop.
	eng.Ingest(makeSpan("plain", "p1", "", t0, t0.Add(5*time.Millisecond), StatusOK,
		map[string]any{"service.name": "other"}))

	clock.Advance(time.Second)
	if decided := eng.ProcessDue(clock.Now()); decided != 3 {
		t.Fatalf("expected 3 decisions, got %d", decided)
	}

	want := map[string]struct {
		sampled bool
		reason  string
	}{
		"slow":  {true, ReasonLatency},
		"attr":  {true, ReasonAttribute},
		"plain": {false, ReasonHashRatioMiss},
	}
	for traceID, expected := range want {
		decision, ok := rec.DecisionFor(traceID)
		if !ok {
			t.Errorf("missing decision for %s", traceID)
			continue
		}
		if decision.Sampled != expected.sampled || decision.Reason != expected.reason {
			t.Errorf("%s: got sampled=%v reason=%q, want sampled=%v reason=%q",
				traceID, decision.Sampled, decision.Reason, expected.sampled, expected.reason)
		}
	}

	if got := len(rec.SpansFor("slow")); got != 1 {
		t.Errorf("slow spans emitted=%d want 1", got)
	}
	if got := len(rec.SpansFor("attr")); got != 2 {
		t.Errorf("attr spans emitted=%d want 2", got)
	}
	if got := len(rec.SpansFor("plain")); got != 0 {
		t.Errorf("dropped plain spans emitted=%d want 0", got)
	}

	stats := eng.Stats()
	if stats.TracesKept != 2 || stats.TracesDropped != 1 {
		t.Fatalf("keep/drop stats wrong: %+v", stats)
	}
}

// TestHashRatioDeterministicAndDistribution pins per-TraceID stability and
// checks that the deterministic fraction is statistically close to configured.
func TestHashRatioDeterministicAndDistribution(t *testing.T) {
	for _, traceID := range []string{"", "a", "trace-123", "4f9c2a1b"} {
		first := HashRatioMatch(traceID, 0.37)
		for i := 0; i < 200; i++ {
			if HashRatioMatch(traceID, 0.37) != first {
				t.Fatalf("HashRatioMatch nondeterministic for %q", traceID)
			}
		}
		if HashFraction(traceID) < 0 || HashFraction(traceID) >= 1 {
			t.Fatalf("HashFraction out of [0,1): %v", HashFraction(traceID))
		}
	}
	if HashRatioMatch("anything", 0) {
		t.Fatal("ratio 0 must match no TraceID")
	}
	if !HashRatioMatch("anything", 1) {
		t.Fatal("ratio 1 must match every TraceID")
	}
	if HashRatioMatch("anything", -0.5) {
		t.Fatal("negative ratio must match nothing")
	}

	const total = 20000
	for _, ratio := range []float64{0.1, 0.5} {
		hits := 0
		for i := 0; i < total; i++ {
			if HashRatioMatch(fmt.Sprintf("trace-%06d", i), ratio) {
				hits++
			}
		}
		fraction := float64(hits) / total
		lo, hi := ratio-0.025, ratio+0.025
		if fraction < lo || fraction > hi {
			t.Fatalf("ratio %.2f distribution %.4f outside [%.3f, %.3f]", ratio, fraction, lo, hi)
		}
	}
}

// TestConfigValidation covers defaults and rejected settings.
func TestConfigValidation(t *testing.T) {
	if _, err := NewEngine(Config{SamplingRatio: 1.5}); err == nil {
		t.Fatal("expected error for ratio > 1")
	} else if !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("expected ErrInvalidConfig wrap, got %v", err)
	}
	if _, err := NewEngine(Config{DecisionWait: -time.Second}); err == nil {
		t.Fatal("expected error for negative DecisionWait")
	}
	if _, err := NewEngine(Config{AttributeRules: []AttributeRule{{All: map[string]any{}}}}); err == nil {
		t.Fatal("expected error for empty attribute rule")
	}
	if _, err := NewEngine(Config{RateLimit: RateLimitConfig{TracesPerSecond: -1}}); err == nil {
		t.Fatal("expected error for negative rate")
	}

	eng, err := NewEngine(DefaultConfig())
	if err != nil {
		t.Fatalf("DefaultConfig should be valid: %v", err)
	}
	cfg := eng.Config()
	if cfg.DecisionWait != defaultDecisionWait || cfg.MaxMemoryBytes != defaultMaxMemoryBytes ||
		cfg.DecisionCacheSize != defaultCacheSize || cfg.DecisionCacheTTL != defaultCacheTTL {
		t.Fatalf("defaults not normalized: %+v", cfg)
	}
	if eng.RateLimiter() != nil {
		t.Fatal("rate limiter should be nil when quota disabled")
	}
}

// TestEngineClose rejects further ingestion and is idempotent.
func TestEngineClose(t *testing.T) {
	eng, err := NewEngine(DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}
	if err := eng.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	if result := eng.Ingest(Span{TraceID: "after-close"}); result.Outcome != OutcomeClosed {
		t.Fatalf("ingest after Close outcome=%v want OutcomeClosed", result.Outcome)
	}
	if err := eng.Close(); err != nil {
		t.Fatalf("second Close should be idempotent: %v", err)
	}
	if decided := eng.ProcessDue(testBase); decided != 0 {
		t.Fatalf("ProcessDue after Close decided=%d", decided)
	}
}
