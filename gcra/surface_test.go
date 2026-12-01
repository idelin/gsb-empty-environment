package gcra_test

import (
	"context"
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-ea634371eb/gcra"
)

func TestAllowConvenienceAndReservationCommit(t *testing.T) {
	limiter := gcra.MustNewGCRA(gcra.MustConfigFromBurstTokens(time.Second, 1))
	now := time.Unix(0, 0)

	if !limiter.Allow(now) {
		t.Fatal("first token with burst capacity one must be allowed")
	}
	if limiter.Allow(now) {
		t.Fatal("second immediate token must be rejected with zero tolerance")
	}

	reservation, decision, err := limiter.Reserve(2, now.Add(time.Second))
	if err != nil || reservation == nil || !decision.Allowed {
		t.Fatalf("reserve after interval: %+v err=%v", decision, err)
	}
	if reservation.Tokens() != 2 {
		t.Fatalf("reservation tokens = %d, want 2", reservation.Tokens())
	}
	reservation.Commit()
	if err := reservation.Rollback(now.Add(time.Second)); !errors.Is(err, gcra.ErrReservationClosed) {
		t.Fatalf("commit then rollback error = %v, want ErrReservationClosed", err)
	}
	if got := limiter.Snapshot().TATNanos; got != 3_000_000_000 {
		t.Fatalf("committed TAT = %d, want 3s", got)
	}
}

func TestCoordinatorDirectConsumeAndRollback(t *testing.T) {
	coordinator := gcra.NewCoordinator(gcra.DefaultCoordinatorConfig())
	key := "direct"
	cfg := gcra.MustConfigFromBurstTokens(10*time.Millisecond, 5)
	if err := coordinator.UpdateConfig(key, cfg, time.Unix(0, 0)); err != nil {
		t.Fatal(err)
	}
	ctx := context.Background()
	decision, err := coordinator.Consume(ctx, key, 3, time.Unix(0, 0))
	if err != nil || !decision.Allowed {
		t.Fatalf("direct consume: %+v err=%v", decision, err)
	}
	if err := coordinator.Rollback(ctx, key, 1, time.Unix(0, 0)); err != nil {
		t.Fatal(err)
	}
	if snapshot := coordinator.KeySnapshot(key); snapshot.TATNanos != 20_000_000 {
		t.Fatalf("TAT after direct rollback = %d, want 20ms", snapshot.TATNanos)
	}
}
