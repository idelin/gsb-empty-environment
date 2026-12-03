package circuitbreaker_test

import (
	"errors"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-465d7679b9/circuitbreaker"
	"prescreen.local/ps-465d7679b9/leaparray"
)

func newBreaker(t *testing.T, rule circuitbreaker.Rule, clock leaparray.Clock) *circuitbreaker.Breaker {
	t.Helper()
	b, err := circuitbreaker.NewWithClock(rule, clock)
	if err != nil {
		t.Fatalf("NewWithClock: %v", err)
	}
	return b
}

func mustAllow(t *testing.T, b *circuitbreaker.Breaker) *circuitbreaker.Token {
	t.Helper()
	tok, err := b.Allow()
	if err != nil {
		t.Fatalf("Allow: %v", err)
	}
	return tok
}

func TestInvalidRulesRejected(t *testing.T) {
	base := circuitbreaker.Rule{
		Strategy:         circuitbreaker.StrategyErrorRatio,
		Threshold:        0.5,
		RetryTimeoutMs:   1000,
		MinRequestAmount: 5,
		StatIntervalMs:   1000,
	}
	bad := []circuitbreaker.Rule{
		func() circuitbreaker.Rule { r := base; r.RetryTimeoutMs = 0; return r }(),
		func() circuitbreaker.Rule { r := base; r.StatIntervalMs = 0; return r }(),
		func() circuitbreaker.Rule { r := base; r.Threshold = 1; return r }(),
		func() circuitbreaker.Rule { r := base; r.Threshold = -0.1; return r }(),
		func() circuitbreaker.Rule {
			r := base
			r.Strategy = circuitbreaker.StrategyErrorCount
			r.Threshold = 0
			return r
		}(),
		func() circuitbreaker.Rule {
			r := base
			r.Strategy = circuitbreaker.StrategyErrorCount
			r.Threshold = 1.5
			return r
		}(),
	}
	for i, rule := range bad {
		if _, err := circuitbreaker.New(rule); !errors.Is(err, circuitbreaker.ErrInvalidRule) {
			t.Fatalf("case %d: expected ErrInvalidRule, got %v", i, err)
		}
	}
	if _, err := circuitbreaker.NewWithClock(base, nil); !errors.Is(err, circuitbreaker.ErrInvalidRule) {
		t.Fatalf("nil clock: expected ErrInvalidRule, got %v", err)
	}
}

func TestErrorRatioTripsWithMinRequestGate(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:         circuitbreaker.StrategyErrorRatio,
		Threshold:        0.5,
		RetryTimeoutMs:   1000,
		MinRequestAmount: 5,
		StatIntervalMs:   1000,
	}
	b := newBreaker(t, rule, clock)

	// 3 failures out of 4: below MinRequestAmount, must stay Closed.
	for i := 0; i < 3; i++ {
		mustAllow(t, b).Error(5)
	}
	mustAllow(t, b).Success(5)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed below minRequestAmount", b.State())
	}

	// The 5th completed call meets the gate with ratio 4/5 = 0.8 > 0.5 and
	// trips immediately; further calls are rejected while Open.
	mustAllow(t, b).Error(5)
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open", b.State())
	}

	// All traffic is blocked while Open.
	if _, err := b.Allow(); !errors.Is(err, circuitbreaker.ErrOpen) {
		t.Fatalf("Allow in Open: err = %v, want ErrOpen", err)
	}
	if stats := b.StatsNow(); stats.Snapshot.Block != 1 {
		t.Fatalf("block count = %d, want 1", stats.Snapshot.Block)
	}
}

func TestErrorRatioBoundaryNotTripped(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:         circuitbreaker.StrategyErrorRatio,
		Threshold:        0.5,
		RetryTimeoutMs:   1000,
		MinRequestAmount: 2,
		StatIntervalMs:   1000,
	}
	b := newBreaker(t, rule, clock)

	// Exactly 50% must not trip (trip requires strictly greater than Threshold).
	mustAllow(t, b).Error(1)
	mustAllow(t, b).Success(1)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed at boundary ratio", b.State())
	}
	mustAllow(t, b).Error(1)
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open after ratio crosses threshold", b.State())
	}
}

func TestSlowRequestRatioStrategy(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:         circuitbreaker.StrategySlowRequestRatio,
		Threshold:        0.5,
		RetryTimeoutMs:   1000,
		MinRequestAmount: 4,
		StatIntervalMs:   2000,
		SampleCount:      4,
		MaxAllowedRtMs:   100,
	}
	b := newBreaker(t, rule, clock)

	// 3 slow of 4 completed: ratio 0.75 > 0.5 after the gate is met.
	mustAllow(t, b).Success(120)
	mustAllow(t, b).Success(80)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed below gate", b.State())
	}
	mustAllow(t, b).Success(150)
	mustAllow(t, b).Success(200)
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open on slow ratio", b.State())
	}

	// Opening resets the observation window; the counters that drove the trip
	// are recorded in the breaker's pre-trip snapshot semantics instead. Reuse
	// a fresh closed breaker to assert the aggregated slow statistics directly.
	clock2 := leaparray.NewFakeClock(time.UnixMilli(0))
	rule2 := rule
	rule2.MinRequestAmount = 100 // never trips during this assertion
	b2 := newBreaker(t, rule2, clock2)
	mustAllow(t, b2).Success(120)
	mustAllow(t, b2).Success(80)
	mustAllow(t, b2).Success(150)
	mustAllow(t, b2).Success(200)
	stats := b2.StatsNow()
	if stats.Snapshot.Slow != 3 || stats.Snapshot.Completed() != 4 {
		t.Fatalf("slow stats wrong: %+v", stats.Snapshot)
	}
}

func TestConsecutiveErrorCountStrategy(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:       circuitbreaker.StrategyErrorCount,
		Threshold:      3,
		RetryTimeoutMs: 500,
		StatIntervalMs: 1000,
	}
	b := newBreaker(t, rule, clock)

	mustAllow(t, b).Error(1)
	mustAllow(t, b).Error(1)
	mustAllow(t, b).Success(1) // streak resets
	mustAllow(t, b).Error(1)
	mustAllow(t, b).Error(1)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed, streak must reset on success", b.State())
	}
	mustAllow(t, b).Error(1)
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open after 3 consecutive errors", b.State())
	}
}

func TestSleepTimeoutThenSingleProbeRecovery(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:       circuitbreaker.StrategyErrorCount,
		Threshold:      1,
		RetryTimeoutMs: 1000,
		StatIntervalMs: 2000,
	}
	b := newBreaker(t, rule, clock)
	mustAllow(t, b).Error(1)
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open", b.State())
	}

	// One millisecond before timeout: still blocked.
	clock.Advance(999 * time.Millisecond)
	if _, err := b.Allow(); !errors.Is(err, circuitbreaker.ErrOpen) {
		t.Fatalf("Allow before timeout: err = %v, want ErrOpen", err)
	}
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open before timeout", b.State())
	}

	// Exactly at timeout: HalfOpen and exactly one probe admitted.
	clock.Advance(time.Millisecond)
	probe := mustAllow(t, b)
	if b.State() != circuitbreaker.StateHalfOpen {
		t.Fatalf("state = %s, want HalfOpen", b.State())
	}
	if _, err := b.Allow(); !errors.Is(err, circuitbreaker.ErrOpen) {
		t.Fatalf("second concurrent probe: err = %v, want ErrOpen", err)
	}

	probe.Success(10)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed after successful probe", b.State())
	}

	// Fresh period: the failure that caused the trip must not linger.
	if stats := b.StatsNow(); stats.Snapshot.Completed() != 0 || stats.ErrorStreak != 0 {
		t.Fatalf("stale stats after recovery: %+v", stats)
	}
	mustAllow(t, b).Success(1)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed", b.State())
	}
}

func TestHalfOpenProbeFailureReopensAndRestartsTimer(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:       circuitbreaker.StrategyErrorCount,
		Threshold:      1,
		RetryTimeoutMs: 1000,
		StatIntervalMs: 2000,
	}
	b := newBreaker(t, rule, clock)
	mustAllow(t, b).Error(1)

	clock.Advance(1000 * time.Millisecond)
	probe := mustAllow(t, b)
	if b.State() != circuitbreaker.StateHalfOpen {
		t.Fatalf("state = %s, want HalfOpen", b.State())
	}

	clock.Advance(100 * time.Millisecond)
	probe.Error(1)
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open after failed probe", b.State())
	}

	// The sleep timer restarts from the probe failure instant (t=1100).
	clock.Advance(999 * time.Millisecond)
	if _, err := b.Allow(); !errors.Is(err, circuitbreaker.ErrOpen) {
		t.Fatalf("Allow before restarted timeout: err = %v, want ErrOpen", err)
	}
	clock.Advance(time.Millisecond)
	probe2 := mustAllow(t, b)
	if b.State() != circuitbreaker.StateHalfOpen {
		t.Fatalf("state = %s, want HalfOpen again", b.State())
	}
	probe2.Success(1)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed", b.State())
	}
}

func TestControlledMultiProbeHalfOpen(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:          circuitbreaker.StrategyErrorCount,
		Threshold:         1,
		RetryTimeoutMs:    500,
		StatIntervalMs:    2000,
		HalfOpenMaxProbes: 3,
	}
	b := newBreaker(t, rule, clock)
	mustAllow(t, b).Error(1)

	clock.Advance(500 * time.Millisecond)
	t1 := mustAllow(t, b)
	t2 := mustAllow(t, b)
	t3 := mustAllow(t, b)
	if b.State() != circuitbreaker.StateHalfOpen {
		t.Fatalf("state = %s, want HalfOpen", b.State())
	}
	// Probe quota exhausted: further calls are isolated and rejected.
	if _, err := b.Allow(); !errors.Is(err, circuitbreaker.ErrOpen) {
		t.Fatalf("4th probe: err = %v, want ErrOpen", err)
	}

	// One failure among the probes reopens even though others succeed.
	t1.Success(1)
	t2.Error(1)
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open on failed probe", b.State())
	}
	// The remaining in-flight probe is stale: its completion must not move
	// the breaker out of Open.
	t3.Success(1)
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, stale probe must not change state", b.State())
	}

	// Next round: all probes succeed -> Closed only after the last one.
	clock.Advance(500 * time.Millisecond)
	p1 := mustAllow(t, b)
	p2 := mustAllow(t, b)
	p3 := mustAllow(t, b)
	p1.Success(1)
	p2.Success(1)
	if b.State() != circuitbreaker.StateHalfOpen {
		t.Fatalf("state = %s, want HalfOpen until all probes finish", b.State())
	}
	p3.Success(1)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed after all probes succeed", b.State())
	}
}

func TestHalfOpenTimeoutReopensAbandonedRound(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:          circuitbreaker.StrategyErrorCount,
		Threshold:         1,
		RetryTimeoutMs:    500,
		StatIntervalMs:    2000,
		HalfOpenTimeoutMs: 800,
	}
	b := newBreaker(t, rule, clock)
	mustAllow(t, b).Error(1)

	clock.Advance(500 * time.Millisecond)
	stuck := mustAllow(t, b)
	if b.State() != circuitbreaker.StateHalfOpen {
		t.Fatalf("state = %s, want HalfOpen", b.State())
	}

	clock.Advance(800 * time.Millisecond)
	if _, err := b.Allow(); !errors.Is(err, circuitbreaker.ErrOpen) {
		t.Fatalf("Allow after half-open timeout: err = %v, want ErrOpen", err)
	}
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open after abandoned round", b.State())
	}
	// The late completion of the stuck probe cannot resurrect the round.
	stuck.Success(1)
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, stale probe must not change state", b.State())
	}
}

func TestStaleWindowDataCannotCauseFalseTrip(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:         circuitbreaker.StrategyErrorRatio,
		Threshold:        0.5,
		RetryTimeoutMs:   500,
		MinRequestAmount: 5,
		StatIntervalMs:   1000,
		SampleCount:      2,
	}
	b := newBreaker(t, rule, clock)

	// Five errors meet the gate with ratio 1.0 > 0.5 and trip the breaker.
	for i := 0; i < 5; i++ {
		mustAllow(t, b).Error(1)
	}
	if b.State() != circuitbreaker.StateOpen {
		t.Fatalf("state = %s, want Open", b.State())
	}

	// Sleep far longer than both the retry timeout and the whole stat span.
	// The old buckets get recycled before any new call is evaluated.
	clock.Advance(5 * time.Second)
	probe := mustAllow(t, b)
	if b.State() != circuitbreaker.StateHalfOpen {
		t.Fatalf("state = %s, want HalfOpen", b.State())
	}
	probe.Success(1)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed after clean probe", b.State())
	}

	// A handful of healthy calls must not trip against the ancient error rate.
	for i := 0; i < 5; i++ {
		mustAllow(t, b).Success(1)
	}
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, stale errors caused a false trip", b.State())
	}
	stats := b.StatsNow()
	// Only the post-recovery calls remain: the probe ran in HalfOpen and was
	// cleared on close, so exactly 5 completed calls are visible.
	if stats.Snapshot.Error != 0 || stats.Snapshot.Completed() != 5 {
		t.Fatalf("history contaminated the new period: %+v", stats.Snapshot)
	}
}

func TestConcurrentTrafficRaceFree(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:          circuitbreaker.StrategyErrorRatio,
		Threshold:         0.5,
		RetryTimeoutMs:    300,
		MinRequestAmount:  10,
		StatIntervalMs:    400,
		SampleCount:       4,
		HalfOpenMaxProbes: 2,
	}
	b := newBreaker(t, rule, clock)

	const goroutines, iterations = 12, 300
	var wg sync.WaitGroup
	wg.Add(goroutines)
	var allowed atomic.Int64
	for g := 0; g < goroutines; g++ {
		go func(seed int) {
			defer wg.Done()
			for i := 0; i < iterations; i++ {
				// Drive many bucket flips and full ring laps while traffic,
				// sleeps and probing interleave.
				clock.Advance(time.Duration((seed+i)%5) * time.Millisecond)
				tok, err := b.Allow()
				if err != nil {
					continue
				}
				allowed.Add(1)
				if (seed+i)%3 == 0 {
					tok.Error(int64(i % 20))
				} else {
					tok.Success(int64(i % 20))
				}
				_ = b.StatsNow()
			}
		}(g)
	}
	wg.Wait()

	if allowed.Load() == 0 {
		t.Fatal("no calls were ever admitted")
	}
	// In-flight accounting must return to zero once every token completed.
	if inflight := b.StatsNow().CurrentInFlight; inflight != 0 {
		t.Fatalf("inflight = %d, want 0", inflight)
	}
	// Every state observed must be one of the three legal states.
	switch s := b.State(); s {
	case circuitbreaker.StateClosed, circuitbreaker.StateOpen, circuitbreaker.StateHalfOpen:
	default:
		t.Fatalf("illegal final state %d", s)
	}
}

func TestConcurrentHalfOpenProbeIsolation(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:          circuitbreaker.StrategyErrorCount,
		Threshold:         1,
		RetryTimeoutMs:    100,
		StatIntervalMs:    1000,
		HalfOpenMaxProbes: 1,
	}
	b := newBreaker(t, rule, clock)
	mustAllow(t, b).Error(1)
	clock.Advance(100 * time.Millisecond)

	// Hold the single probe slot open so contenders race for a full quota.
	holder := mustAllow(t, b)
	if b.State() != circuitbreaker.StateHalfOpen {
		t.Fatalf("state = %s, want HalfOpen", b.State())
	}

	const contenders = 64
	var wg sync.WaitGroup
	wg.Add(contenders)
	var probes, rejects atomic.Int64
	for i := 0; i < contenders; i++ {
		go func() {
			defer wg.Done()
			tok, err := b.Allow()
			if err != nil {
				rejects.Add(1)
				return
			}
			probes.Add(1)
			tok.Success(1)
		}()
	}
	wg.Wait()

	if probes.Load() != 0 || rejects.Load() != contenders {
		t.Fatalf("probes = %d rejects = %d, want zero extra probes", probes.Load(), rejects.Load())
	}

	holder.Success(1)
	if b.State() != circuitbreaker.StateClosed {
		t.Fatalf("state = %s, want Closed after the sole probe succeeds", b.State())
	}
}

func TestInFlightAndResponseTimeStats(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	rule := circuitbreaker.Rule{
		Strategy:         circuitbreaker.StrategySlowRequestRatio,
		Threshold:        0.9,
		RetryTimeoutMs:   1000,
		MinRequestAmount: 100,
		StatIntervalMs:   1000,
		MaxAllowedRtMs:   100,
	}
	b := newBreaker(t, rule, clock)

	t1 := mustAllow(t, b)
	t2 := mustAllow(t, b)
	if got := b.StatsNow().CurrentInFlight; got != 2 {
		t.Fatalf("inflight = %d, want 2", got)
	}
	clock.Advance(25 * time.Millisecond)
	t1.Complete(nil) // auto-measured RT = 25ms
	t2.Complete(errors.New("boom"))

	stats := b.StatsNow()
	if stats.CurrentInFlight != 0 {
		t.Fatalf("inflight = %d, want 0", stats.CurrentInFlight)
	}
	if stats.Snapshot.Completed() != 2 || stats.Snapshot.Success != 1 || stats.Snapshot.Error != 1 {
		t.Fatalf("completion counters wrong: %+v", stats.Snapshot)
	}
	if stats.Snapshot.RTSamples != 2 || stats.Snapshot.RTSumMs != 50 {
		t.Fatalf("RT accounting wrong: %+v", stats.Snapshot)
	}
	// Double completion must be ignored.
	t1.Success(1)
	if got := b.StatsNow().Snapshot.Completed(); got != 2 {
		t.Fatalf("completed = %d after double-complete, want 2", got)
	}
}
