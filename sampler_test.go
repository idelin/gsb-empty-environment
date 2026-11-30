package tailsampling

import (
	"fmt"
	"testing"
	"time"
)

var testBaseTime = time.Unix(1_700_000_000, 0)

func engineSpan(traceID, spanID, parentID string, start, end int64, domain string) Span {
	return testSpan(traceID, spanID, parentID, start, end, domain)
}

func newTestEngine(t *testing.T, cfg Config) *Engine {
	t.Helper()
	cfg.Now = func() time.Time { return testBaseTime }
	engine, err := NewEngine(cfg)
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	return engine
}

func TestDecisionWaitAndAlwaysSampleOnError(t *testing.T) {
	cfg := Config{
		DecisionWait:        5 * time.Second,
		MaxTraces:           10,
		AlwaysSampleOnError: true,
		Probabilistic:       &ProbabilisticConfig{Percentage: 0},
	}
	engine := newTestEngine(t, cfg)

	root := engineSpan("trace-error", "root", "", 0, 100, "")
	if _, err := engine.AddSpanAt(root, testBaseTime); err != nil {
		t.Fatalf("AddSpanAt root: %v", err)
	}
	errorSpan := engineSpan("trace-error", "child", "root", 20, 80, "")
	errorSpan.Status = StatusError
	if _, err := engine.AddSpanAt(errorSpan, testBaseTime.Add(time.Second)); err != nil {
		t.Fatalf("AddSpanAt child: %v", err)
	}

	decisions := engine.Tick(testBaseTime.Add(5 * time.Second))
	if len(decisions) != 1 {
		t.Fatalf("decisions = %d, want 1", len(decisions))
	}
	decision := decisions[0]
	if !decision.Sampled || decision.Reason != ReasonError || decision.Policy != PolicyAlwaysSampleOnError {
		t.Fatalf("unexpected error decision: %#v", decision)
	}
	if decision.Early {
		t.Fatal("decision at the end of the window should not be marked early")
	}
	if decision.SpanCount != 2 {
		t.Fatalf("span count = %d", decision.SpanCount)
	}
	if cached, ok := engine.DecisionFor("trace-error"); !ok || cached != decision {
		t.Fatalf("cached decision mismatch: %#v, %v", cached, ok)
	}
}

func TestLateSpanWithoutTickInheritsCachedDecision(t *testing.T) {
	cfg := Config{
		DecisionWait:        5 * time.Second,
		MaxTraces:           10,
		AlwaysSampleOnError: true,
		Probabilistic:       &ProbabilisticConfig{Percentage: 0},
	}
	engine := newTestEngine(t, cfg)

	if _, err := engine.AddSpanAt(engineSpan("trace-late", "root", "", 0, 100, ""), testBaseTime); err != nil {
		t.Fatalf("AddSpanAt: %v", err)
	}
	lateError := engineSpan("trace-late", "late", "root", 10, 20, "")
	lateError.Status = StatusError
	result, err := engine.AddSpanAt(lateError, testBaseTime.Add(6*time.Second))
	if err != nil {
		t.Fatalf("AddSpanAt late: %v", err)
	}
	if !result.Decided || !result.Late {
		t.Fatalf("late span should be decided from cache: %#v", result)
	}
	if result.Decision.Sampled {
		t.Fatalf("original trace had no error and should remain dropped: %#v", result.Decision)
	}
	if len(result.Expired) != 1 {
		t.Fatalf("expired decisions = %d, want 1", len(result.Expired))
	}

	if _, ok := engine.ActiveTrace("trace-late"); ok {
		t.Fatal("late span must not recreate an active trace")
	}
	if count, ok := engine.LateSpanCount("trace-late"); !ok || count != 1 {
		t.Fatalf("late span count = %d, ok = %v", count, ok)
	}
	if stats := engine.Stats(); stats.LateSpans != 1 || stats.ActiveTraces != 0 {
		t.Fatalf("stats = %#v", stats)
	}
}

func TestLateSpanKeepsOriginalDecisionEvenWhenFeaturesWouldChange(t *testing.T) {
	cfg := Config{
		DecisionWait:        2 * time.Second,
		MaxTraces:           4,
		AlwaysSampleOnError: true,
		Probabilistic:       &ProbabilisticConfig{Percentage: 0},
	}
	engine := newTestEngine(t, cfg)

	if _, err := engine.AddSpanAt(engineSpan("trace-consistent", "root", "", 0, 100, ""), testBaseTime); err != nil {
		t.Fatalf("AddSpanAt: %v", err)
	}
	decisions := engine.Tick(testBaseTime.Add(2 * time.Second))
	if len(decisions) != 1 || decisions[0].Sampled {
		t.Fatalf("original decision = %#v", decisions)
	}
	original := decisions[0]

	lateError := engineSpan("trace-consistent", "late-error", "root", 10, 20, "")
	lateError.Status = StatusError
	result, err := engine.AddSpanAt(lateError, testBaseTime.Add(3*time.Second))
	if err != nil {
		t.Fatalf("AddSpanAt late: %v", err)
	}
	if !result.Decided || !result.Late {
		t.Fatalf("late result = %#v", result)
	}
	if result.Decision != original {
		t.Fatalf("late span split the trace decision: got %#v, want %#v", result.Decision, original)
	}
}

func TestMemoryLimitEarlyDecisionAndBoundedCache(t *testing.T) {
	cfg := Config{
		DecisionWait:     time.Hour,
		MaxTraces:        2,
		MaxDecisionCache: 2,
		Probabilistic:    &ProbabilisticConfig{Percentage: 0},
	}
	engine := newTestEngine(t, cfg)

	for i, traceID := range []string{"trace-a", "trace-b", "trace-c"} {
		at := testBaseTime.Add(time.Duration(i) * time.Second)
		if _, err := engine.AddSpanAt(engineSpan(traceID, "root", "", 0, 10, ""), at); err != nil {
			t.Fatalf("AddSpanAt %s: %v", traceID, err)
		}
	}
	if stats := engine.Stats(); stats.ActiveTraces != 2 || stats.EvictedTraces != 1 || stats.CachedDecisions != 1 {
		t.Fatalf("stats after overflow = %#v", stats)
	}
	oldest, ok := engine.DecisionFor("trace-a")
	if !ok {
		t.Fatal("oldest trace should have been decided, not dropped")
	}
	if !oldest.Early {
		t.Fatal("overflow decision should be marked early")
	}
	if _, ok := engine.ActiveTrace("trace-a"); ok {
		t.Fatal("oldest trace should no longer be active")
	}

	// A late span for the evicted trace must follow its original decision and
	// must not create a third active trace.
	result, err := engine.AddSpanAt(engineSpan("trace-a", "late", "root", 5, 6, ""), testBaseTime.Add(3*time.Second))
	if err != nil {
		t.Fatalf("AddSpanAt late: %v", err)
	}
	if !result.Decided || !result.Late || result.Decision != oldest {
		t.Fatalf("late result = %#v", result)
	}
	if stats := engine.Stats(); stats.ActiveTraces != 2 {
		t.Fatalf("active traces = %d", stats.ActiveTraces)
	}

	// Fill the decision cache and verify both active traces and cached
	// decisions stay under their hard caps.
	for i, traceID := range []string{"trace-d", "trace-e"} {
		at := testBaseTime.Add(time.Duration(4+i) * time.Second)
		if _, err := engine.AddSpanAt(engineSpan(traceID, "root", "", 0, 10, ""), at); err != nil {
			t.Fatalf("AddSpanAt %s: %v", traceID, err)
		}
	}
	stats := engine.Stats()
	if stats.ActiveTraces > cfg.MaxTraces {
		t.Fatalf("active traces overflowed: %d", stats.ActiveTraces)
	}
	if stats.CachedDecisions > cfg.MaxDecisionCache {
		t.Fatalf("decision cache overflowed: %d", stats.CachedDecisions)
	}
	if stats.EvictedTraces != 3 {
		t.Fatalf("evicted traces = %d, want 3", stats.EvictedTraces)
	}
}

func TestCompositeRateLimitUsesSpanTokensPerSecond(t *testing.T) {
	cfg := Config{
		DecisionWait:     time.Hour,
		MaxTraces:        20,
		LatencyThreshold: time.Nanosecond,
		LatencyMode:      LatencyTraceSpan,
		Probabilistic:    &ProbabilisticConfig{Percentage: 0},
		RateLimit:        &RateLimitConfig{SpansPerSecond: 4, Burst: 4},
	}
	engine := newTestEngine(t, cfg)

	addTrace := func(traceID string, at time.Time) {
		for i, id := range []string{"r", "c1", "c2"} {
			parent := ""
			if i > 0 {
				parent = "r"
			}
			if _, err := engine.AddSpanAt(engineSpan(traceID, id, parent, 0, 100, ""), at); err != nil {
				t.Fatalf("AddSpanAt %s/%s: %v", traceID, id, err)
			}
		}
	}

	addTrace("trace-rate-1", testBaseTime)
	d1, ok := engine.DecideTrace("trace-rate-1", testBaseTime)
	if !ok || !d1.Sampled || d1.Reason != ReasonLatency {
		t.Fatalf("first trace should pass quota: %#v, %v", d1, ok)
	}

	addTrace("trace-rate-2", testBaseTime)
	d2, ok := engine.DecideTrace("trace-rate-2", testBaseTime)
	if !ok || d2.Sampled || d2.Reason != ReasonRateLimited {
		t.Fatalf("second trace should be denied by quota: %#v, %v", d2, ok)
	}
	if !d2.RateLimited {
		t.Fatalf("denied decision should carry RateLimited: %#v", d2)
	}

	addTrace("trace-rate-3", testBaseTime.Add(time.Second))
	d3, ok := engine.DecideTrace("trace-rate-3", testBaseTime.Add(time.Second))
	if !ok || !d3.Sampled || d3.Reason != ReasonLatency {
		t.Fatalf("quota should refill after one second: %#v, %v", d3, ok)
	}
}

func TestAlwaysSampleOnErrorBypassesQuota(t *testing.T) {
	cfg := Config{
		DecisionWait:        time.Hour,
		MaxTraces:           10,
		AlwaysSampleOnError: true,
		Probabilistic:       &ProbabilisticConfig{Percentage: 0},
		RateLimit:           &RateLimitConfig{SpansPerSecond: 1, Burst: 1},
	}
	engine := newTestEngine(t, cfg)
	for i, id := range []string{"r", "c1", "c2", "c3", "c4"} {
		parent := ""
		if i > 0 {
			parent = "r"
		}
		span := engineSpan("trace-error-quota", id, parent, 0, 100, "")
		if id == "c4" {
			span.Status = StatusError
		}
		if _, err := engine.AddSpanAt(span, testBaseTime); err != nil {
			t.Fatalf("AddSpanAt %s: %v", id, err)
		}
	}
	decision, ok := engine.DecideTrace("trace-error-quota", testBaseTime)
	if !ok || !decision.Sampled || decision.Reason != ReasonError {
		t.Fatalf("error must bypass span quota: %#v, %v", decision, ok)
	}
}

func TestStringAttributePolicies(t *testing.T) {
	cfg := Config{
		DecisionWait:     time.Hour,
		MaxTraces:        10,
		StringAttributes: []StringAttributePolicy{{Key: "http.status_code", Value: "5", Match: MatchPrefix}},
		Probabilistic:    &ProbabilisticConfig{Percentage: 0},
	}
	engine := newTestEngine(t, cfg)
	span := engineSpan("trace-attr", "root", "", 0, 100, "")
	span.Attributes = map[string]string{"http.status_code": "503"}
	if _, err := engine.AddSpanAt(span, testBaseTime); err != nil {
		t.Fatalf("AddSpanAt: %v", err)
	}
	decision, ok := engine.DecideTrace("trace-attr", testBaseTime)
	if !ok || !decision.Sampled || decision.Reason != ReasonAttribute {
		t.Fatalf("attribute decision = %#v, %v", decision, ok)
	}

	cfgRe := Config{
		DecisionWait:     time.Hour,
		MaxTraces:        10,
		StringAttributes: []StringAttributePolicy{{Key: "http.route", Value: `^/api/v[12]/`, Match: MatchRegexp}},
		Probabilistic:    &ProbabilisticConfig{Percentage: 0},
	}
	engineRe := newTestEngine(t, cfgRe)
	span = engineSpan("trace-attr-re", "root", "", 0, 10, "")
	span.Attributes = map[string]string{"http.route": "/api/v2/users"}
	if _, err := engineRe.AddSpanAt(span, testBaseTime); err != nil {
		t.Fatalf("AddSpanAt: %v", err)
	}
	decision, ok = engineRe.DecideTrace("trace-attr-re", testBaseTime)
	if !ok || !decision.Sampled || decision.Reason != ReasonAttribute {
		t.Fatalf("regexp attribute decision = %#v, %v", decision, ok)
	}
}

func TestLatencyModes(t *testing.T) {
	build := func(traceID string) {
		engine, err := NewEngine(Config{
			DecisionWait:     time.Hour,
			MaxTraces:        10,
			LatencyThreshold: 1200 * time.Nanosecond,
			LatencyMode:      LatencyTraceSpan,
			Probabilistic:    &ProbabilisticConfig{Percentage: 0},
			Now:              func() time.Time { return testBaseTime },
		})
		if err != nil {
			t.Fatalf("NewEngine: %v", err)
		}
		// Two independent roots make root duration (1000) differ from the whole
		// corrected trace span (2000).
		if _, err := engine.AddSpanAt(engineSpan(traceID, "a-root", "", 0, 1000, "host"), testBaseTime); err != nil {
			t.Fatalf("AddSpanAt: %v", err)
		}
		if _, err := engine.AddSpanAt(engineSpan(traceID, "b-root", "", 1000, 2000, "host"), testBaseTime); err != nil {
			t.Fatalf("AddSpanAt: %v", err)
		}

		traceSpanDecision, _ := engine.DecideTrace(traceID, testBaseTime)
		if !traceSpanDecision.Sampled {
			t.Fatalf("trace-span mode should sample: %#v", traceSpanDecision)
		}

		rootEngine, err := NewEngine(Config{
			DecisionWait:     time.Hour,
			MaxTraces:        10,
			LatencyThreshold: 1200 * time.Nanosecond,
			LatencyMode:      LatencyRootSpan,
			Probabilistic:    &ProbabilisticConfig{Percentage: 0},
			Now:              func() time.Time { return testBaseTime },
		})
		if err != nil {
			t.Fatalf("NewEngine root: %v", err)
		}
		if _, err := rootEngine.AddSpanAt(engineSpan(traceID, "a-root", "", 0, 1000, "host"), testBaseTime); err != nil {
			t.Fatalf("AddSpanAt root: %v", err)
		}
		if _, err := rootEngine.AddSpanAt(engineSpan(traceID, "b-root", "", 1000, 2000, "host"), testBaseTime); err != nil {
			t.Fatalf("AddSpanAt root2: %v", err)
		}
		rootDecision, _ := rootEngine.DecideTrace(traceID, testBaseTime)
		if rootDecision.Sampled {
			t.Fatalf("root-span mode should not sample: %#v", rootDecision)
		}
	}
	build("trace-latency")
}

func TestProbabilisticIsDeterministic(t *testing.T) {
	if TraceSampleFraction(validTraceID) != TraceSampleFraction(validTraceID) {
		t.Fatal("trace fraction must be deterministic")
	}
	fraction := TraceSampleFraction(validTraceID)
	if fraction < 0 || fraction >= 1 {
		t.Fatalf("fraction = %v", fraction)
	}

	all := newTestEngine(t, Config{
		DecisionWait:  time.Hour,
		MaxTraces:     10,
		Probabilistic: &ProbabilisticConfig{Percentage: 100},
	})
	if _, err := all.AddSpanAt(engineSpan("trace-prob-all", "root", "", 0, 1, ""), testBaseTime); err != nil {
		t.Fatalf("AddSpanAt: %v", err)
	}
	d, _ := all.DecideTrace("trace-prob-all", testBaseTime)
	if !d.Sampled || d.Reason != ReasonProbabilistic {
		t.Fatalf("100%% probability should sample: %#v", d)
	}

	none := newTestEngine(t, Config{
		DecisionWait:  time.Hour,
		MaxTraces:     10,
		Probabilistic: &ProbabilisticConfig{Percentage: 0},
	})
	if _, err := none.AddSpanAt(engineSpan("trace-prob-none", "root", "", 0, 1, ""), testBaseTime); err != nil {
		t.Fatalf("AddSpanAt: %v", err)
	}
	d, _ = none.DecideTrace("trace-prob-none", testBaseTime)
	if d.Sampled || d.Reason != ReasonProbabilisticDrop {
		t.Fatalf("0%% probability should drop: %#v", d)
	}
}

func TestInvalidConfigRejected(t *testing.T) {
	cases := []Config{
		{MaxTraces: 0},
		{MaxTraces: 1, DecisionWait: -time.Second},
		{MaxTraces: 1, Probabilistic: &ProbabilisticConfig{Percentage: 101}},
		{MaxTraces: 1, RateLimit: &RateLimitConfig{SpansPerSecond: 0}},
		{MaxTraces: 1, StringAttributes: []StringAttributePolicy{{Key: "x", Value: "[", Match: MatchRegexp}}},
	}
	for i, cfg := range cases {
		if _, err := NewEngine(cfg); err == nil {
			t.Fatalf("config %d should be rejected", i)
		}
	}
}

func TestEngineIntegratesOutOfOrderAndClockCorrection(t *testing.T) {
	cfg := Config{
		DecisionWait:        time.Hour,
		MaxTraces:           10,
		AlwaysSampleOnError: true,
		Probabilistic:       &ProbabilisticConfig{Percentage: 0},
	}
	engine := newTestEngine(t, cfg)

	// Grandchild arrives before its parent, and the parent's clock appears
	// shifted far behind the root clock.
	if _, err := engine.AddSpanAt(engineSpan("trace-integration", "grandchild", "child", 10, 50, "host-b"), testBaseTime); err != nil {
		t.Fatalf("AddSpanAt grandchild: %v", err)
	}
	if _, err := engine.AddSpanAt(engineSpan("trace-integration", "child", "root", 100, 900, "host-b"), testBaseTime.Add(time.Second)); err != nil {
		t.Fatalf("AddSpanAt child: %v", err)
	}
	root := engineSpan("trace-integration", "root", "", 1000, 2000, "host-a")
	if _, err := engine.AddSpanAt(root, testBaseTime.Add(2*time.Second)); err != nil {
		t.Fatalf("AddSpanAt root: %v", err)
	}
	errorLeaf := engineSpan("trace-integration", "error-leaf", "grandchild", 20, 40, "host-b")
	errorLeaf.Status = StatusError
	if _, err := engine.AddSpanAt(errorLeaf, testBaseTime.Add(3*time.Second)); err != nil {
		t.Fatalf("AddSpanAt error leaf: %v", err)
	}

	trace, ok := engine.ActiveTrace("trace-integration")
	if !ok {
		t.Fatal("trace should be active before the decision window")
	}
	if pending := trace.PendingOrphans(); len(pending) != 0 {
		t.Fatalf("pending orphans = %v", pending)
	}
	child, _ := trace.Span("child")
	grandchild, _ := trace.Span("grandchild")
	if child.ClockOffset != 900 || grandchild.ClockOffset != 900 {
		t.Fatalf("host-b offset = %d/%d", child.ClockOffset, grandchild.ClockOffset)
	}
	if child.CorrectedStartTime != 1000 || child.CorrectedEndTime != 1800 {
		t.Fatalf("child corrected = [%d,%d]", child.CorrectedStartTime, child.CorrectedEndTime)
	}
	if grandchild.CorrectedStartTime != 910 || grandchild.CorrectedEndTime != 950 {
		t.Fatalf("grandchild corrected = [%d,%d]", grandchild.CorrectedStartTime, grandchild.CorrectedEndTime)
	}

	decision, ok := engine.DecideTrace("trace-integration", testBaseTime.Add(4*time.Second))
	if !ok || !decision.Sampled || decision.Reason != ReasonError || decision.SpanCount != 4 {
		t.Fatalf("integration decision = %#v, %v", decision, ok)
	}
}

func TestAssemblerEvictsOldestWhenBounded(t *testing.T) {
	assembler := NewAssembler(2)
	for _, traceID := range []string{"ta", "tb", "tc"} {
		if _, err := assembler.AddSpan(testSpan(traceID, "root", "", 0, 10, "")); err != nil {
			t.Fatalf("AddSpan %s: %v", traceID, err)
		}
	}
	if assembler.Len() != 2 {
		t.Fatalf("assembler length = %d", assembler.Len())
	}
	if _, ok := assembler.Get("ta"); ok {
		t.Fatal("oldest assembler trace should be evicted")
	}
	if _, ok := assembler.Get("tc"); !ok {
		t.Fatal("newest assembler trace should remain")
	}
}

func TestActiveHeapIsCompactedUnderChurn(t *testing.T) {
	cfg := Config{
		DecisionWait:     time.Millisecond,
		MaxTraces:        2,
		MaxDecisionCache: 2,
		Probabilistic:    &ProbabilisticConfig{Percentage: 0},
	}
	engine := newTestEngine(t, cfg)
	for i := 0; i < 2000; i++ {
		at := testBaseTime.Add(time.Duration(i) * 2 * time.Millisecond)
		traceID := fmt.Sprintf("churn-%d", i)
		if _, err := engine.AddSpanAt(engineSpan(traceID, "root", "", 0, 1, ""), at); err != nil {
			t.Fatalf("AddSpanAt %s: %v", traceID, err)
		}
	}
	stats := engine.Stats()
	if stats.ActiveTraces > cfg.MaxTraces {
		t.Fatalf("active traces overflowed: %d", stats.ActiveTraces)
	}
	if stats.CachedDecisions > cfg.MaxDecisionCache {
		t.Fatalf("decision cache overflowed: %d", stats.CachedDecisions)
	}
	if len(engine.activeHeap) > len(engine.active)*2+64 {
		t.Fatalf("active heap grew without bound: heap=%d active=%d", len(engine.activeHeap), len(engine.active))
	}
}

func TestEngineConcurrentAdds(t *testing.T) {
	cfg := Config{
		DecisionWait:  time.Hour,
		MaxTraces:     256,
		Probabilistic: &ProbabilisticConfig{Percentage: 0},
	}
	engine := newTestEngine(t, cfg)
	const workers = 8
	const perWorker = 64
	errs := make(chan error, workers*perWorker)
	done := make(chan struct{}, workers)
	for worker := 0; worker < workers; worker++ {
		go func(worker int) {
			defer func() { done <- struct{}{} }()
			for i := 0; i < perWorker; i++ {
				traceID := fmt.Sprintf("concurrent-%d-%d", worker, i)
				_, err := engine.AddSpanAt(engineSpan(traceID, "root", "", 0, 10, ""), testBaseTime)
				if err != nil {
					errs <- err
				}
			}
		}(worker)
	}
	for worker := 0; worker < workers; worker++ {
		<-done
	}
	close(errs)
	for err := range errs {
		t.Fatalf("concurrent add: %v", err)
	}
}
