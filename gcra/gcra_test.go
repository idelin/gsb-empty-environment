package gcra_test

import (
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-ea634371eb/gcra"
)

func TestGCRAExactBurstAndSteadyRate(t *testing.T) {
	clock := gcra.NewFakeClock(time.Unix(0, 0))
	limiter := gcra.MustNewGCRA(gcra.MustConfigFromBurstTokens(100*time.Millisecond, 5))

	for i := int64(1); i <= 5; i++ {
		decision, err := limiter.Consume(1, clock.Now())
		if err != nil {
			t.Fatalf("consume %d: %v", i, err)
		}
		if !decision.Allowed {
			t.Fatalf("burst request %d rejected: retry=%s", i, decision.RetryAfter)
		}
		want := time.Duration(i) * 100 * time.Millisecond
		if decision.TAT != time.Unix(0, int64(want)) {
			t.Fatalf("request %d TAT = %v, want %v", i, decision.TAT, want)
		}
	}

	rejected, err := limiter.Consume(1, clock.Now())
	if err != nil {
		t.Fatal(err)
	}
	if rejected.Allowed {
		t.Fatal("sixth immediate request must be rejected")
	}
	if want := 100 * time.Millisecond; rejected.RetryAfter != want {
		t.Fatalf("RetryAfter = %s, want %s", rejected.RetryAfter, want)
	}

	clock.Advance(99 * time.Millisecond)
	almost, err := limiter.Consume(1, clock.Now())
	if err != nil {
		t.Fatal(err)
	}
	if almost.Allowed || almost.RetryAfter != time.Millisecond {
		t.Fatalf("at +99ms decision = allowed=%v retry=%s, want rejected retry=1ms", almost.Allowed, almost.RetryAfter)
	}

	clock.Advance(time.Millisecond)
	steady, err := limiter.Consume(1, clock.Now())
	if err != nil {
		t.Fatal(err)
	}
	if !steady.Allowed {
		t.Fatalf("request at exact retry time rejected: %+v", steady)
	}
	if want := int64(600 * time.Millisecond); steady.TATNanos != want {
		t.Fatalf("steady TAT = %d, want %d", steady.TATNanos, want)
	}
}

func TestGCRAArbitraryQuantityReservationAndRollback(t *testing.T) {
	limiter := gcra.MustNewGCRA(gcra.MustConfigFromBurstTokens(10*time.Millisecond, 3))
	now := time.Unix(0, 0)

	reservation, decision, err := limiter.Reserve(4, now)
	if err != nil {
		t.Fatal(err)
	}
	if reservation == nil || !decision.Allowed {
		t.Fatalf("reserve 4 failed: reservation=%v decision=%+v", reservation, decision)
	}
	if got := limiter.Snapshot().TATNanos; got != 40_000_000 {
		t.Fatalf("TAT after reserve 4 = %d, want 40ms", got)
	}
	if err := reservation.Rollback(now); err != nil {
		t.Fatalf("rollback reservation: %v", err)
	}
	if got := limiter.Snapshot().TATNanos; got != 0 {
		t.Fatalf("TAT after rollback = %d, want 0", got)
	}
	if err := reservation.Rollback(now); !errors.Is(err, gcra.ErrReservationClosed) {
		t.Fatalf("double rollback error = %v, want ErrReservationClosed", err)
	}

	decision, err = limiter.Consume(3, now)
	if err != nil || !decision.Allowed {
		t.Fatalf("consume 3 after rollback failed: %+v err=%v", decision, err)
	}
	if got := limiter.Snapshot().TATNanos; got != 30_000_000 {
		t.Fatalf("TAT after consume 3 = %d, want 30ms", got)
	}

	rejected, err := limiter.Consume(1, now)
	if err != nil {
		t.Fatal(err)
	}
	if rejected.Allowed || rejected.RetryAfter != 10*time.Millisecond {
		t.Fatalf("batch-aware rejection = %+v, want retry 10ms", rejected)
	}

	if err := limiter.Rollback(3, now); err != nil {
		t.Fatal(err)
	}
	if got := limiter.Snapshot().TATNanos; got != 0 {
		t.Fatalf("TAT after direct rollback = %d, want 0", got)
	}
}

func TestGCRAHotConfigRescalesTATWithoutNegativeDelay(t *testing.T) {
	clock := gcra.NewFakeClock(time.Unix(0, 0))
	limiter := gcra.MustNewGCRA(gcra.MustConfigFromBurstTokens(100*time.Millisecond, 5))

	for i := 0; i < 5; i++ {
		decision, err := limiter.Consume(1, clock.Now())
		if err != nil || !decision.Allowed {
			t.Fatalf("warm burst %d: %+v err=%v", i, decision, err)
		}
	}
	if got := limiter.Snapshot().TATNanos; got != 500_000_000 {
		t.Fatalf("pre-update TAT = %d, want 500ms", got)
	}

	if err := limiter.UpdateConfig(gcra.MustConfigFromBurstTokens(10*time.Millisecond, 5), clock.Now()); err != nil {
		t.Fatal(err)
	}
	snapshot := limiter.Snapshot()
	if snapshot.TATNanos < clock.Now().UnixNano() {
		t.Fatalf("rescaled TAT %d is before now %d", snapshot.TATNanos, clock.Now().UnixNano())
	}
	if want := int64(50_000_000); snapshot.TATNanos != want {
		t.Fatalf("fast-rate TAT = %d, want 50ms", snapshot.TATNanos)
	}

	rejected, err := limiter.Consume(1, clock.Now())
	if err != nil {
		t.Fatal(err)
	}
	if rejected.Allowed || rejected.RetryAfter != 10*time.Millisecond {
		t.Fatalf("post-update decision = %+v, want retry 10ms", rejected)
	}

	clock.Advance(40 * time.Millisecond)
	if err := limiter.UpdateConfig(gcra.MustConfigFromBurstTokens(1*time.Second, 5), clock.Now()); err != nil {
		t.Fatal(err)
	}
	snapshot = limiter.Snapshot()
	now := clock.Now().UnixNano()
	if snapshot.TATNanos < now {
		t.Fatalf("slow-rate TAT %d before now %d", snapshot.TATNanos, now)
	}
	if want := now + int64(10*time.Millisecond)*100; snapshot.TATNanos != want {
		t.Fatalf("slow-rate TAT = %d, want %d", snapshot.TATNanos, want)
	}

	for _, interval := range []time.Duration{time.Nanosecond, time.Millisecond, time.Second, 10 * time.Second} {
		cfg, err := gcra.NewConfig(interval, interval*4)
		if err != nil {
			continue
		}
		if err := limiter.UpdateConfig(cfg, clock.Now()); err != nil {
			t.Fatalf("update to interval %s: %v", interval, err)
		}
		decision, err := limiter.Consume(1, clock.Now())
		if err != nil {
			t.Fatalf("consume after update %s: %v", interval, err)
		}
		if decision.RetryAfter < 0 {
			t.Fatalf("negative RetryAfter after update %s: %s", interval, decision.RetryAfter)
		}
	}
}

func TestConfigFromRateIsIntegerNanoseconds(t *testing.T) {
	cfg, err := gcra.ConfigFromRate(250, 4)
	if err != nil {
		t.Fatal(err)
	}
	if cfg.EmissionInterval != 4*time.Millisecond {
		t.Fatalf("interval = %s, want 4ms", cfg.EmissionInterval)
	}
	if cfg.DelayVariationTolerance != 12*time.Millisecond {
		t.Fatalf("tolerance = %s, want 12ms", cfg.DelayVariationTolerance)
	}
	if cfg.BurstCapacity() != 4 {
		t.Fatalf("burst capacity = %d, want 4", cfg.BurstCapacity())
	}
}
