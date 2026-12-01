package tailsampling

import (
	"fmt"
	"reflect"
	"strings"
	"testing"
	"time"
)

// fixedMemorySpan builds one span with a fixed-size attribute payload so every
// trace in the memory test weighs exactly the same deterministic number of
// bytes.
func fixedMemorySpan(id string) Span {
	return Span{
		TraceID:   id,
		SpanID:    "span-" + id,
		Name:      "op",
		StartTime: testBase,
		EndTime:   testBase.Add(time.Millisecond),
		Status:    StatusOK,
		Attributes: map[string]any{
			"pad": strings.Repeat("x", 64),
		},
	}
}

// TestMemoryHardCapEarlyEvictionOrder is the key memory-safety verification:
// with a cap equal to two traces' worth of bytes, the third arriving trace
// forces an early decision for the oldest trace, then each new trace evicts
// the next oldest. Eviction decisions must (a) happen before decisionWait,
// (b) follow earliest-arrival order exactly, (c) keep ActiveBytes at or below
// the hard cap after every Ingest, and (d) eventually decide every trace
// exactly once.
func TestMemoryHardCapEarlyEvictionOrder(t *testing.T) {
	clock := NewFakeClock(testBase)
	probe := fixedMemorySpan("mem-trace-00")
	traceWeight := traceOverheadBytes + SpanByteSize(&probe)
	capBytes := 2 * traceWeight

	cfg := Config{
		DecisionWait:   time.Hour, // never due via the window during ingestion
		MaxMemoryBytes: capBytes,
		SamplingRatio:  1, // no limiter: every verdict is a keep
		SampleErrors:   false,
	}
	eng, rec := newTestEngine(t, clock, cfg)

	const count = 12
	ids := make([]string, count)
	for i := range ids {
		ids[i] = fmt.Sprintf("mem-trace-%02d", i)
	}

	for _, id := range ids {
		result := eng.Ingest(fixedMemorySpan(id))
		stats := eng.Stats()
		if stats.ActiveBytes > capBytes {
			t.Fatalf("after ingest %s: ActiveBytes=%d exceeds hard cap %d", id, stats.ActiveBytes, capBytes)
		}
		if stats.ActiveBytes < 0 {
			t.Fatalf("ActiveBytes went negative: %d", stats.ActiveBytes)
		}
		// Every pressure-driven result must report decisions in arrival order.
		for _, d := range result.EarlyDecisions {
			if d.Trigger != TriggerMemoryPressure || !d.Early {
				t.Fatalf("early decision %+v not marked memory pressure", d)
			}
			if !d.DecidedAt.Equal(testBase) {
				t.Fatalf("early decision for %s decided at %v, want virtual base %v", d.TraceID, d.DecidedAt, testBase)
			}
		}
	}

	// Cap holds exactly two traces; traces 0..count-3 are evicted early while
	// traces count-2 and count-1 remain pending.
	stats := eng.Stats()
	if stats.EarlyEvictions != count-2 {
		t.Fatalf("EarlyEvictions=%d want %d", stats.EarlyEvictions, count-2)
	}
	if stats.ActiveTraces != 2 {
		t.Fatalf("ActiveTraces=%d want 2", stats.ActiveTraces)
	}
	if stats.ActiveBytes != 2*traceWeight {
		t.Fatalf("ActiveBytes=%d want %d", stats.ActiveBytes, 2*traceWeight)
	}

	var earlyOrder []string
	for _, decision := range rec.Decisions() {
		if decision.Trigger == TriggerMemoryPressure {
			earlyOrder = append(earlyOrder, decision.TraceID)
		}
	}
	wantEarly := ids[:count-2]
	if !reflect.DeepEqual(earlyOrder, wantEarly) {
		t.Fatalf("eviction order\n got %v\nwant %v", earlyOrder, wantEarly)
	}

	// Early-evicted traces were kept (ratio 1, no quota) and their single
	// buffered span was emitted with the decision.
	for _, id := range wantEarly {
		if spans := rec.SpansFor(id); len(spans) != 1 {
			t.Errorf("early-evicted %s emitted %d spans, want 1", id, len(spans))
		}
		decision, ok := rec.DecisionFor(id)
		if !ok || !decision.Sampled || decision.Reason != ReasonHashRatio {
			t.Errorf("early-evicted %s decision wrong: %+v ok=%v", id, decision, ok)
		}
	}

	// Advance past the (very long) decision wait and drain the two survivors.
	clock.Advance(time.Hour + time.Second)
	if decided := eng.ProcessDue(clock.Now()); decided != 2 {
		t.Fatalf("ProcessDue drained %d traces, want 2", decided)
	}

	allDecisions := rec.Decisions()
	if len(allDecisions) != count {
		t.Fatalf("total decisions=%d want %d", len(allDecisions), count)
	}
	decisionCount := make(map[string]int, count)
	for _, decision := range allDecisions {
		decisionCount[decision.TraceID]++
	}
	for _, id := range ids {
		if decisionCount[id] != 1 {
			t.Errorf("trace %s decided %d times, want exactly 1", id, decisionCount[id])
		}
	}

	stats = eng.Stats()
	if stats.ActiveTraces != 0 || stats.ActiveBytes != 0 {
		t.Fatalf("pending state not drained: %+v", stats)
	}
	if stats.TracesDecided != count || stats.TracesKept != count || stats.TracesDropped != 0 {
		t.Fatalf("final decision stats wrong: %+v", stats)
	}
	if rec.SpanCount() != count {
		t.Fatalf("emitted spans=%d want %d (one per kept trace)", rec.SpanCount(), count)
	}
}

// TestMemoryCapEvictsOldestUnderUnevenSizes verifies that with variable trace
// sizes the eviction loop drains enough oldest traces to restore the cap and
// never rejects spans.
func TestMemoryCapEvictsOldestUnderUnevenSizes(t *testing.T) {
	clock := NewFakeClock(testBase)
	cfg := Config{
		DecisionWait:   time.Hour,
		MaxMemoryBytes: 4096, // deliberately tiny
		SamplingRatio:  1,
	}
	eng, rec := newTestEngine(t, clock, cfg)

	ids := []string{"big-1", "small-1", "big-2", "small-2", "big-3"}
	for i, id := range ids {
		padLen := 1024
		if strings.HasPrefix(id, "small") {
			padLen = 8
		}
		span := Span{
			TraceID:   id,
			SpanID:    "s",
			Name:      "op",
			StartTime: testBase,
			EndTime:   testBase.Add(time.Millisecond),
			Status:    StatusOK,
			Attributes: map[string]any{
				"pad": strings.Repeat("z", padLen+((i%2)*16)),
			},
		}
		result := eng.Ingest(span)
		stats := eng.Stats()
		if stats.ActiveBytes > cfg.MaxMemoryBytes {
			t.Fatalf("cap violated after %s: %d > %d (early=%d)",
				id, stats.ActiveBytes, cfg.MaxMemoryBytes, len(result.EarlyDecisions))
		}
	}

	// Everything was decided (either early or by the final drain), no trace
	// was lost and every decision is unique.
	clock.Advance(time.Hour)
	eng.ProcessDue(clock.Now())
	if rec.DecisionCount() != len(ids) {
		t.Fatalf("decisions=%d want %d", rec.DecisionCount(), len(ids))
	}
	seen := map[string]int{}
	for _, d := range rec.Decisions() {
		seen[d.TraceID]++
	}
	for _, id := range ids {
		if seen[id] != 1 {
			t.Errorf("trace %s decisions=%d", id, seen[id])
		}
	}
	if stats := eng.Stats(); stats.ActiveTraces != 0 || stats.ActiveBytes != 0 {
		t.Fatalf("leftover pending: %+v", stats)
	}
}
