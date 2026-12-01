package sched

import (
	"context"
	"testing"
	"time"
)

func TestJobValidateAndNormalize(t *testing.T) {
	valid := &Job{ID: "j", CronExpr: "0 0 29 2 *", Timezone: "America/New_York",
		Concurrency: ConcurrencyReplace, Misfire: MisfireCatchUpAllWithLimit, CatchUpLimit: 5, Enabled: true}
	if err := valid.Validate(); err != nil {
		t.Fatalf("valid job rejected: %v", err)
	}
	valid.Normalize()
	if valid.Concurrency != ConcurrencyReplace || valid.Misfire != MisfireCatchUpAllWithLimit || valid.CatchUpLimit != 5 {
		t.Fatalf("Normalize changed explicit values: %+v", valid)
	}

	defaults := &Job{ID: "d", CronExpr: "* * * * *"}
	if err := defaults.Validate(); err != nil {
		t.Fatal(err)
	}
	defaults.Normalize()
	if defaults.Concurrency != ConcurrencyAllow || defaults.Misfire != MisfireSkipAll {
		t.Fatalf("defaults = %q/%q; want allow/skip_all", defaults.Concurrency, defaults.Misfire)
	}
	catchDefault := &Job{ID: "c", CronExpr: "* * * * *", Misfire: MisfireCatchUpAllWithLimit}
	catchDefault.Normalize()
	if catchDefault.CatchUpLimit != DefaultCatchUpLimit {
		t.Fatalf("default catch-up limit = %d; want %d", catchDefault.CatchUpLimit, DefaultCatchUpLimit)
	}

	invalid := []*Job{
		{CronExpr: "* * * * *"},         // missing id
		{ID: "x"},                       // missing expr
		{ID: "x", CronExpr: "bad cron"}, // bad expr
		{ID: "x", CronExpr: "* * * * *", Timezone: "Not/AZone"}, // bad timezone
		{ID: "x", CronExpr: "* * * * *", Concurrency: "bogus"},
		{ID: "x", CronExpr: "* * * * *", Misfire: "bogus"},
		{ID: "x", CronExpr: "* * * * *", Misfire: MisfireCatchUpAllWithLimit, CatchUpLimit: -1},
	}
	for i, job := range invalid {
		if err := job.Validate(); err == nil {
			t.Errorf("invalid job[%d] %+v passed validation", i, job)
		}
	}

	loc, err := valid.Location()
	if err != nil || loc == nil {
		t.Fatalf("Location() = %v err=%v", loc, err)
	}
	utcLoc, err := (&Job{CronExpr: "* * * * *"}).Location()
	if err != nil || utcLoc != time.UTC {
		t.Fatalf("empty timezone should default to UTC, got %v err=%v", utcLoc, err)
	}
}

func TestNewRequiresStores(t *testing.T) {
	if _, err := New(Config{}); err == nil {
		t.Fatal("New with no stores should fail")
	}
	if _, err := New(Config{Jobs: NewMemoryJobStore()}); err == nil {
		t.Fatal("New with jobs but no leases should fail")
	}
	scheduler, err := New(Config{Jobs: NewMemoryJobStore(), Leases: NewMemoryLeaseStore()})
	if err != nil {
		t.Fatalf("New with required stores: %v", err)
	}
	if scheduler.OwnerID() == "" {
		t.Fatal("OwnerID should be auto-generated")
	}
	scheduler.Close()
}

func TestMemoryLeaseRenew(t *testing.T) {
	ctx := context.Background()
	store := NewMemoryLeaseStore()
	key := SlotKey{JobID: "renew", ScheduledAt: time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)}
	now := key.ScheduledAt
	lease, won, err := store.ClaimSlot(ctx, key, "owner", time.Minute, now)
	if err != nil || !won {
		t.Fatalf("claim: lease=%+v won=%v err=%v", lease, won, err)
	}
	if err := store.RenewSlot(ctx, key, lease.Token, 2*time.Minute, now.Add(30*time.Second)); err != nil {
		t.Fatalf("RenewSlot: %v", err)
	}
	renewed, err := store.GetSlot(ctx, key)
	if err != nil {
		t.Fatal(err)
	}
	if want := now.Add(30 * time.Second).Add(2 * time.Minute); !renewed.ExpiresAt.Equal(want) {
		t.Fatalf("expires = %s; want %s", renewed.ExpiresAt, want)
	}
	if err := store.RenewSlot(ctx, key, "wrong-token", time.Minute, now); err == nil {
		t.Fatal("RenewSlot with mismatched token should fail")
	}
}
