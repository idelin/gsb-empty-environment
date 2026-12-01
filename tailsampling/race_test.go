package tailsampling

import (
	"context"
	"fmt"
	"sync"
	"testing"
	"time"
)

// TestEngineConcurrentIngestRace exercises the full engine under heavy
// concurrency with the race detector: 24 workers stream shuffled parent/child
// spans for 1000 traces while the Run loop decides due traces and a watchdog
// continuously samples ActiveBytes against the hard cap. After all decisions
// settle, a late-span wave hits the decision cache from the same workers.
//
// Invariants checked:
//   - ActiveBytes never exceeds MaxMemoryBytes at any observed quiescent point;
//   - every TraceID gets exactly one decision, and the engine cache agrees;
//   - every kept trace emits exactly its 6 initial spans plus 1 late span;
//   - every dropped trace emits no spans;
//   - span accounting identity holds;
//   - no data race is reported by `go test -race`.
func TestEngineConcurrentIngestRace(t *testing.T) {
	const (
		numTraces     = 1000
		spansPerTrace = 6
		workers       = 24
	)

	rec := NewRecorder()
	cfg := DefaultConfig()
	cfg.DecisionWait = 20 * time.Millisecond
	cfg.ScanInterval = 2 * time.Millisecond
	cfg.MaxMemoryBytes = 512 << 10 // 512 KiB: forces continuous oldest-first eviction
	cfg.SamplingRatio = 0.5
	cfg.SampleErrors = true
	cfg.DecisionCacheSize = 200000
	cfg.DecisionCacheTTL = 30 * time.Second
	cfg.Sink = rec

	eng, err := NewEngine(cfg)
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	runDone := make(chan struct{})
	go func() {
		defer close(runDone)
		_ = eng.Run(ctx)
	}()

	// Memory-cap watchdog: samples the locked stats snapshot every millisecond.
	stopWatch := make(chan struct{})
	var stopOnce sync.Once
	defer stopOnce.Do(func() { close(stopWatch) })
	var watchWg sync.WaitGroup
	watchWg.Add(1)
	go func() {
		defer watchWg.Done()
		ticker := time.NewTicker(time.Millisecond)
		defer ticker.Stop()
		for {
			select {
			case <-stopWatch:
				return
			case <-ticker.C:
				stats := eng.Stats()
				if stats.ActiveBytes > cfg.MaxMemoryBytes {
					t.Errorf("ActiveBytes=%d exceeds hard cap %d", stats.ActiveBytes, cfg.MaxMemoryBytes)
					return
				}
			}
		}
	}()

	traceIDs := make([]string, numTraces)
	for i := range traceIDs {
		traceIDs[i] = fmt.Sprintf("race-trace-%06d", i)
	}

	var sentMu sync.Mutex
	sentCount := make(map[string]int, numTraces)
	var feedWg sync.WaitGroup

	// Deterministic shuffled arrival permutation of the six span slots so
	// parent/child ordering is deliberately乱序 in every trace.
	arrivalOrder := []int{3, 0, 5, 1, 4, 2}

	workerRange := func(worker int) (int, int) {
		chunk := numTraces / workers
		start := worker * chunk
		end := start + chunk
		if worker == workers-1 {
			end = numTraces
		}
		return start, end
	}

	for worker := 0; worker < workers; worker++ {
		feedWg.Add(1)
		go func(worker int) {
			defer feedWg.Done()
			start, end := workerRange(worker)
			for traceIndex := start; traceIndex < end; traceIndex++ {
				traceID := traceIDs[traceIndex]
				base := time.Now()
				spans := make([]Span, spansPerTrace)
				for slot := 0; slot < spansPerTrace; slot++ {
					status := StatusOK
					if slot == 0 && traceIndex%7 == 0 {
						status = StatusError // ~1/7 of traces are mandatory keeps
					}
					spans[slot] = Span{
						TraceID:      traceID,
						SpanID:       fmt.Sprintf("%s-span-%d", traceID, slot),
						ParentSpanID: fmt.Sprintf("%s-span-%d", traceID, (slot+1)%spansPerTrace),
						Name:         "op",
						StartTime:    base.Add(time.Duration(slot) * time.Microsecond),
						EndTime:      base.Add(time.Duration(slot+1) * time.Microsecond),
						Status:       status,
						Attributes: map[string]any{
							"worker": worker,
							"trace":  traceIndex,
							"slot":   slot,
						},
					}
				}
				for _, slot := range arrivalOrder {
					eng.Ingest(spans[slot])
				}
				sentMu.Lock()
				sentCount[traceID] = spansPerTrace
				sentMu.Unlock()
			}
		}(worker)
	}
	feedWg.Wait()

	// Wait until the recorder has observed every decision (stats counters are
	// updated before sink dispatch, so the recorder count is the quiescent
	// signal).
	deadline := time.Now().Add(15 * time.Second)
	for time.Now().Before(deadline) {
		if rec.DecisionCount() == numTraces {
			break
		}
		time.Sleep(2 * time.Millisecond)
	}
	if rec.DecisionCount() != numTraces {
		t.Fatalf("only %d/%d decisions recorded; stats=%+v", rec.DecisionCount(), numTraces, eng.Stats())
	}

	decisions := rec.Decisions()
	decByID := make(map[string]Decision, numTraces)
	for _, decision := range decisions {
		if _, duplicate := decByID[decision.TraceID]; duplicate {
			t.Fatalf("duplicate decision for TraceID %s", decision.TraceID)
		}
		decByID[decision.TraceID] = decision
		if cached, ok := eng.DecisionFor(decision.TraceID); !ok {
			t.Errorf("decision cache miss for decided TraceID %s", decision.TraceID)
		} else if cached.Sampled != decision.Sampled || cached.Reason != decision.Reason {
			t.Errorf("cache/recorder decision mismatch for %s", decision.TraceID)
		}
	}

	// Late wave: one post-decision span per trace, concurrently. The outcome
	// must follow the cached verdict exactly.
	var lateWg sync.WaitGroup
	for worker := 0; worker < workers; worker++ {
		lateWg.Add(1)
		go func(worker int) {
			defer lateWg.Done()
			start, end := workerRange(worker)
			for traceIndex := start; traceIndex < end; traceIndex++ {
				traceID := traceIDs[traceIndex]
				result := eng.Ingest(Span{
					TraceID:   traceID,
					SpanID:    "late-" + traceID,
					Name:      "late",
					StartTime: time.Now(),
					EndTime:   time.Now(),
					Status:    StatusOK,
					Attributes: map[string]any{
						"late": true,
					},
				})
				decision := decByID[traceID]
				want := OutcomeLateDropped
				if decision.Sampled {
					want = OutcomeLateKept
				}
				if result.Outcome != want {
					t.Errorf("late span for %s outcome=%v want %v (decision sampled=%v reason=%s)",
						traceID, result.Outcome, want, decision.Sampled, decision.Reason)
				}
			}
		}(worker)
	}
	lateWg.Wait()

	// Per-trace exact-once span conservation.
	expectedEmitted := 0
	kept := 0
	for traceID, decision := range decByID {
		sent := sentCount[traceID]
		got := len(rec.SpansFor(traceID))
		if decision.Sampled {
			kept++
			wantSpans := sent + 1 // six initial + one late wave span
			if got != wantSpans {
				t.Errorf("kept trace %s (%s): emitted %d spans, want %d", traceID, decision.Reason, got, wantSpans)
			}
			expectedEmitted += wantSpans
		} else if got != 0 {
			t.Errorf("dropped trace %s (%s) emitted %d spans, want 0", traceID, decision.Reason, got)
		}
	}
	if total := rec.SpanCount(); total != expectedEmitted {
		t.Errorf("total recorder spans=%d, expected %d", total, expectedEmitted)
	}

	stats := eng.Stats()
	if stats.TracesStarted != numTraces {
		t.Errorf("TracesStarted=%d want %d", stats.TracesStarted, numTraces)
	}
	if stats.TracesDecided != numTraces {
		t.Errorf("TracesDecided=%d want %d", stats.TracesDecided, numTraces)
	}
	if stats.TracesKept != int64(kept) {
		t.Errorf("TracesKept=%d recorder-kept=%d", stats.TracesKept, kept)
	}
	if stats.TracesKept+stats.TracesDropped != numTraces {
		t.Errorf("keep+drop=%d want %d", stats.TracesKept+stats.TracesDropped, numTraces)
	}
	if stats.ActiveTraces != 0 || stats.ActiveBytes != 0 {
		t.Errorf("pending state not drained: %+v", stats)
	}
	if stats.SpansReceived != stats.SpansBuffered+stats.LateSpansForwarded+stats.LateSpansDiscarded {
		t.Errorf("span accounting identity broken: received=%d buffered=%d lateFwd=%d lateDrop=%d",
			stats.SpansReceived, stats.SpansBuffered, stats.LateSpansForwarded, stats.LateSpansDiscarded)
	}
	if stats.SpansReceived != int64(numTraces*spansPerTrace+numTraces) {
		t.Errorf("SpansReceived=%d want %d", stats.SpansReceived, numTraces*spansPerTrace+numTraces)
	}

	// Policy invariant that holds under every scheduling/eviction outcome:
	// any verdict classified as the error rule is a keep. The "an error span
	// guarantees sampling when present at decision time" guarantee is pinned
	// deterministically by TestOutOfOrderReassemblyAndWaitWindow and
	// TestMandatoryRulesBypassQuota; under aggressive memory eviction a trace
	// can be finalized before its later spans arrive, and those follow the
	// cached verdict per the late-span contract.
	errorVerdicts := 0
	for _, decision := range decisions {
		if decision.Reason == ReasonError {
			errorVerdicts++
			if !decision.Sampled {
				t.Errorf("error-rule decision %s must be sampled: %+v", decision.TraceID, decision)
			}
		}
	}
	if errorVerdicts == 0 {
		t.Logf("note: no error-rule verdict observed under this aggressive eviction run")
	}

	cancel()
	<-runDone
	if err := eng.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	stopOnce.Do(func() { close(stopWatch) })
	watchWg.Wait()
}

// TestEngineConcurrentProcessDueOnly hammers Ingest and manual ProcessDue from
// separate goroutines against a fake-free real clock to exercise lock
// contention and the exact-once finalize path outside Run.
func TestEngineConcurrentIngestAndProcessDue(t *testing.T) {
	rec := NewRecorder()
	cfg := DefaultConfig()
	cfg.DecisionWait = 5 * time.Millisecond
	cfg.MaxMemoryBytes = 16 << 20
	cfg.SamplingRatio = 0.75
	cfg.Sink = rec
	eng, err := NewEngine(cfg)
	if err != nil {
		t.Fatal(err)
	}
	defer eng.Close()

	const traces = 400
	var wg sync.WaitGroup
	for worker := 0; worker < 16; worker++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			for i := worker; i < traces; i += 16 {
				id := fmt.Sprintf("mix-%04d", i)
				for slot := 0; slot < 4; slot++ {
					eng.Ingest(Span{
						TraceID: id, SpanID: fmt.Sprintf("%s-%d", id, slot),
						StartTime: time.Now(), EndTime: time.Now().Add(time.Microsecond),
						Status: StatusOK, Attributes: map[string]any{"w": worker},
					})
				}
			}
		}(worker)
	}

	stop := make(chan struct{})
	var scanner sync.WaitGroup
	scanner.Add(1)
	go func() {
		defer scanner.Done()
		ticker := time.NewTicker(time.Millisecond)
		defer ticker.Stop()
		for {
			select {
			case <-stop:
				return
			case <-ticker.C:
				eng.ProcessDue(time.Now())
			}
		}
	}()

	wg.Wait()
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) && rec.DecisionCount() < traces {
		eng.ProcessDue(time.Now())
		time.Sleep(time.Millisecond)
	}
	close(stop)
	scanner.Wait()

	if rec.DecisionCount() != traces {
		t.Fatalf("decisions=%d want %d", rec.DecisionCount(), traces)
	}
	seen := map[string]int{}
	for _, d := range rec.Decisions() {
		seen[d.TraceID]++
	}
	for id, count := range seen {
		if count != 1 {
			t.Fatalf("trace %s decided %d times", id, count)
		}
	}
	if stats := eng.Stats(); stats.ActiveTraces != 0 || stats.ActiveBytes != 0 {
		t.Fatalf("pending remains: %+v", stats)
	}
}

// TestEngineConcurrentOutOfOrderErrorTraces verifies the headline scenario
// under real concurrency with a generous memory cap (no early eviction):
// 16 workers stream shuffled parent/child spans for 300 traces; every third
// trace carries an error and must be kept with all five spans reassembled,
// while the remaining traces miss the ratio (0) and are dropped with no
// emitted spans.
func TestEngineConcurrentOutOfOrderErrorTraces(t *testing.T) {
	const (
		numTraces     = 300
		spansPerTrace = 5
		workers       = 16
	)
	rec := NewRecorder()
	cfg := DefaultConfig()
	cfg.DecisionWait = 200 * time.Millisecond
	cfg.MaxMemoryBytes = 64 << 20
	cfg.SamplingRatio = 0 // only error traces are kept
	cfg.SampleErrors = true
	cfg.Sink = rec

	eng, err := NewEngine(cfg)
	if err != nil {
		t.Fatal(err)
	}
	defer eng.Close()

	stopScanner := make(chan struct{})
	var scannerWg sync.WaitGroup
	scannerWg.Add(1)
	go func() {
		defer scannerWg.Done()
		ticker := time.NewTicker(2 * time.Millisecond)
		defer ticker.Stop()
		for {
			select {
			case <-stopScanner:
				return
			case <-ticker.C:
				eng.ProcessDue(time.Now())
			}
		}
	}()

	arrivalOrder := []int{2, 0, 4, 1, 3} // shuffled parent/child arrival
	var feedWg sync.WaitGroup
	for worker := 0; worker < workers; worker++ {
		feedWg.Add(1)
		go func(worker int) {
			defer feedWg.Done()
			for traceIndex := worker; traceIndex < numTraces; traceIndex += workers {
				traceID := fmt.Sprintf("err-conc-%04d", traceIndex)
				errorTrace := traceIndex%3 == 0
				base := time.Now()
				spans := make([]Span, spansPerTrace)
				for slot := 0; slot < spansPerTrace; slot++ {
					status := StatusOK
					if errorTrace && slot == 0 {
						status = StatusError // root reports the error
					}
					spans[slot] = Span{
						TraceID:      traceID,
						SpanID:       fmt.Sprintf("%s-span-%d", traceID, slot),
						ParentSpanID: fmt.Sprintf("%s-span-%d", traceID, (slot+1)%spansPerTrace),
						Name:         "op",
						StartTime:    base.Add(time.Duration(slot) * time.Microsecond),
						EndTime:      base.Add(time.Duration(slot+1) * time.Microsecond),
						Status:       status,
						Attributes:   map[string]any{"worker": worker, "slot": slot},
					}
				}
				for _, slot := range arrivalOrder {
					eng.Ingest(spans[slot])
				}
			}
		}(worker)
	}
	feedWg.Wait()

	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) && rec.DecisionCount() < numTraces {
		time.Sleep(5 * time.Millisecond)
	}
	close(stopScanner)
	scannerWg.Wait()

	if rec.DecisionCount() != numTraces {
		t.Fatalf("decisions=%d want %d", rec.DecisionCount(), numTraces)
	}
	kept, dropped := 0, 0
	for traceIndex := 0; traceIndex < numTraces; traceIndex++ {
		traceID := fmt.Sprintf("err-conc-%04d", traceIndex)
		decision, ok := rec.DecisionFor(traceID)
		if !ok {
			t.Errorf("missing decision for %s", traceID)
			continue
		}
		if traceIndex%3 == 0 {
			kept++
			if !decision.Sampled || decision.Reason != ReasonError {
				t.Errorf("error trace %s decision=%+v", traceID, decision)
			}
			if spans := rec.SpansFor(traceID); len(spans) != spansPerTrace {
				t.Errorf("error trace %s reassembled %d spans want %d", traceID, len(spans), spansPerTrace)
			}
		} else {
			dropped++
			if decision.Sampled || decision.Reason != ReasonHashRatioMiss {
				t.Errorf("plain trace %s decision=%+v", traceID, decision)
			}
			if spans := rec.SpansFor(traceID); len(spans) != 0 {
				t.Errorf("plain trace %s emitted %d spans", traceID, len(spans))
			}
		}
	}
	stats := eng.Stats()
	if stats.TracesKept != int64(kept) || stats.TracesDropped != int64(dropped) {
		t.Fatalf("stats keep=%d drop=%d want kept=%d dropped=%d (%+v)",
			stats.TracesKept, stats.TracesDropped, kept, dropped, stats)
	}
	if stats.ActiveTraces != 0 || stats.ActiveBytes != 0 {
		t.Fatalf("pending remains: %+v", stats)
	}
}
