package tailsampling

import (
	"fmt"
	"math"
	"testing"
	"time"
)

// TestTokenBucketConservationVirtualClock verifies token accounting with a
// virtual clock: burst grants, denial, time refill and the conservation
// identity consumed + available == initial burst + gross accrued (when the
// burst cap has not discarded refill).
func TestTokenBucketConservationVirtualClock(t *testing.T) {
	clock := NewFakeClock(testBase)
	bucket := NewTokenBucket(5, 100, clock) // 5 tokens/s, burst 100
	now := clock.Now()

	if !bucket.AllowN(now, 100) {
		t.Fatal("initial burst of 100 should be grantable")
	}
	if available := bucket.Available(now); math.Abs(available) > 1e-9 {
		t.Fatalf("balance after draining burst = %v, want 0", available)
	}
	if bucket.Allow(now) {
		t.Fatal("grant with empty bucket must be denied")
	}

	clock.Advance(2 * time.Second) // accrues exactly 10 tokens, cap 100 not binding
	now = clock.Now()
	available := bucket.Available(now)
	if math.Abs(available-10) > 1e-9 {
		t.Fatalf("available after 2s refill = %v, want 10", available)
	}
	granted, denied, consumed := bucket.Counters()
	// AllowN(100) is one successful grant attempt consuming 100 tokens; the
	// following Allow call is one denied attempt.
	if granted != 1 || denied != 1 || math.Abs(consumed-100) > 1e-9 {
		t.Fatalf("counters g=%d d=%d consumed=%v", granted, denied, consumed)
	}

	// Conservation identity: every token is either consumed or still available;
	// the bucket started with burst tokens and accrued rate*elapsed gross.
	if got := consumed + available; math.Abs(got-(100+bucket.Accrued())) > 1e-9 {
		t.Fatalf("token conservation broken: consumed=%v available=%v accrued=%v sum=%v want=%v",
			consumed, available, bucket.Accrued(), got, 100+bucket.Accrued())
	}

	// Refill far beyond the burst must clamp the balance to burst.
	clock.Advance(time.Hour)
	if available := bucket.Available(clock.Now()); math.Abs(available-100) > 1e-9 {
		t.Fatalf("burst cap not applied: available=%v want 100", available)
	}
}

// TestTokenBucketRateSingleTokenSteps checks the common Allow(1) path and
// that a 10/s bucket with burst 10 admits exactly 10 traces per virtual second.
func TestTokenBucketOneTokenPerSecond(t *testing.T) {
	clock := NewFakeClock(testBase)
	bucket := NewTokenBucket(10, 10, clock)
	now := clock.Now()
	for i := 0; i < 10; i++ {
		if !bucket.Allow(now) {
			t.Fatalf("burst grant %d failed", i)
		}
	}
	if bucket.Allow(now) {
		t.Fatal("11th grant at t0 must be denied")
	}
	clock.Advance(time.Second)
	for i := 0; i < 10; i++ {
		if !bucket.Allow(clock.Now()) {
			t.Fatalf("post-refill grant %d failed", i)
		}
	}
	if bucket.Allow(clock.Now()) {
		t.Fatal("grant after second batch must be denied")
	}
	granted, denied, _ := bucket.Counters()
	if granted != 20 || denied != 2 {
		t.Fatalf("granted=%d denied=%d want 20/2", granted, denied)
	}
}

// TestEngineGlobalRateQuotaPerSecond drives batches of hash-selected traces
// across virtual seconds and asserts the global quota bounds keeps and that
// every denied hash candidate is recorded as rate_limited with matching
// bucket counters.
func TestEngineGlobalRateQuotaPerSecond(t *testing.T) {
	clock := NewFakeClock(testBase)
	cfg := Config{
		DecisionWait:  time.Second,
		SamplingRatio: 1, // every non-mandatory trace reaches the bucket
		SampleErrors:  false,
		RateLimit:     RateLimitConfig{TracesPerSecond: 10, Burst: 10},
	}
	eng, rec := newTestEngine(t, clock, cfg)
	t0 := clock.Now()

	ingestBatch := func(prefix string, n int, at time.Time) {
		for i := 0; i < n; i++ {
			id := fmt.Sprintf("%s-%d", prefix, i)
			eng.Ingest(makeSpan(id, "s", "", at, at.Add(time.Millisecond), StatusOK, nil))
		}
	}

	// Five batches of exactly the per-second quota, each decided one second
	// after ingestion; the bucket refills to burst each virtual second.
	for batch := 0; batch < 5; batch++ {
		at := t0.Add(time.Duration(batch) * time.Second)
		ingestBatch(fmt.Sprintf("quota-%d", batch), 10, at)
		clock.Advance(time.Second)
		if decided := eng.ProcessDue(clock.Now()); decided != 10 {
			t.Fatalf("batch %d: decided=%d want 10", batch, decided)
		}
	}
	stats := eng.Stats()
	if stats.TracesKept != 50 || stats.TracesDropped != 0 || stats.RateLimited != 0 {
		t.Fatalf("exact-quota batches stats wrong: %+v", stats)
	}

	// An over-quota batch of 20 in one second: only 10 tokens available.
	at := clock.Now()
	ingestBatch("over-quota", 20, at)
	clock.Advance(time.Second)
	if decided := eng.ProcessDue(clock.Now()); decided != 20 {
		t.Fatalf("over-quota batch decided=%d want 20", decided)
	}
	stats = eng.Stats()
	if stats.TracesKept != 60 || stats.TracesDropped != 10 || stats.RateLimited != 10 {
		t.Fatalf("over-quota stats wrong: %+v", stats)
	}
	granted, denied, consumed := eng.RateLimiter().Counters()
	if granted != 60 || denied != 10 || math.Abs(consumed-60) > 1e-9 {
		t.Fatalf("engine/bucket accounting mismatch: g=%d d=%d consumed=%v", granted, denied, consumed)
	}

	rateLimitedDecisions := 0
	for _, decision := range rec.Decisions() {
		if decision.Reason == ReasonRateLimited {
			rateLimitedDecisions++
			if decision.Sampled {
				t.Errorf("rate-limited decision %s must be dropped", decision.TraceID)
			}
		}
	}
	if rateLimitedDecisions != 10 {
		t.Fatalf("rate_limited decisions=%d want 10", rateLimitedDecisions)
	}
}

// TestMandatoryRulesBypassQuota guarantees error/latency/attribute traces are
// sampled even when the token bucket is exhausted; only hash candidates are
// throttled.
func TestMandatoryRulesBypassQuota(t *testing.T) {
	clock := NewFakeClock(testBase)
	cfg := Config{
		DecisionWait:  time.Second,
		SamplingRatio: 1,
		SampleErrors:  true,
		RateLimit:     RateLimitConfig{TracesPerSecond: 1, Burst: 1},
	}
	eng, rec := newTestEngine(t, clock, cfg)
	t0 := clock.Now()

	// Three hash candidates arrive first in FIFO order, then the mandatory
	// error trace. The single burst token goes to plain-0.
	for i := 0; i < 3; i++ {
		eng.Ingest(makeSpan(fmt.Sprintf("plain-%d", i), "s", "", t0, t0.Add(time.Millisecond), StatusOK, nil))
	}
	eng.Ingest(makeSpan("mandatory-error", "e", "", t0, t0.Add(time.Millisecond), StatusError, nil))

	clock.Advance(time.Second)
	eng.ProcessDue(clock.Now())

	stats := eng.Stats()
	if stats.TracesKept != 2 || stats.TracesDropped != 2 || stats.RateLimited != 2 {
		t.Fatalf("mandatory-bypass stats wrong: %+v", stats)
	}
	errorDecision, ok := rec.DecisionFor("mandatory-error")
	if !ok || !errorDecision.Sampled || errorDecision.Reason != ReasonError {
		t.Fatalf("error trace must be kept regardless of quota: %+v ok=%v", errorDecision, ok)
	}
	for id, wantReason := range map[string]string{
		"plain-0": ReasonHashRatio,
		"plain-1": ReasonRateLimited,
		"plain-2": ReasonRateLimited,
	} {
		decision, ok := rec.DecisionFor(id)
		if !ok || decision.Reason != wantReason {
			t.Errorf("%s reason=%q ok=%v want %q", id, decision.Reason, ok, wantReason)
		}
	}
	granted, denied, _ := eng.RateLimiter().Counters()
	if granted != 1 || denied != 2 {
		t.Fatalf("bucket g=%d d=%d want 1/2 (mandatory trace never bills)", granted, denied)
	}
}
