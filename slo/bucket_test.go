package slo_test

import (
	"math"
	"testing"
	"time"

	"prescreen.local/ps-d69247a44e/slo"
)

func utcDate(year int, month time.Month, day, hour, minute int) time.Time {
	return time.Date(year, month, day, hour, minute, 0, 0, time.UTC)
}

func TestVirtualClockDeterministicAdvance(t *testing.T) {
	start := utcDate(2026, 1, 15, 10, 0)
	clock := slo.NewVirtualClock(start)
	if !clock.Now().Equal(start) {
		t.Fatalf("initial clock = %v, want %v", clock.Now(), start)
	}
	got := clock.Advance(90 * time.Second)
	if !got.Equal(start.Add(90*time.Second)) || !clock.Now().Equal(got) {
		t.Fatalf("advance mismatch: now=%v returned=%v", clock.Now(), got)
	}
	clock.Set(start.Add(-time.Hour))
	if !clock.Now().Equal(start.Add(-time.Hour)) {
		t.Fatalf("Set failed: %v", clock.Now())
	}
}

func TestBurnRateFormulaAndZeroTrafficProtection(t *testing.T) {
	clock := slo.NewVirtualClock(utcDate(2026, 1, 15, 12, 0))
	store := slo.NewStore(clock, slo.WithGrace(24*time.Hour))
	now := clock.Now()

	empty := slo.EvaluateWindow(store, now, 5*time.Minute, 0.999)
	if empty.HasTraffic || empty.Total != 0 || empty.Good != 0 || empty.Errors != 0 {
		t.Fatalf("empty window must read zero, got %+v", empty)
	}
	if empty.ErrorRate != 0 || empty.BurnRate != 0 ||
		math.IsNaN(empty.BurnRate) || math.IsInf(empty.BurnRate, 0) {
		t.Fatalf("zero-traffic rates must be finite zero, got er=%v burn=%v", empty.ErrorRate, empty.BurnRate)
	}

	// target 0.5 -> budget 0.5 is exact in float64; 25/100 = 0.25 exact;
	// burn = 0.25/0.5 = 0.5 exact.
	if report := store.Ingest(now, 100, 75); !report.Accepted {
		t.Fatalf("ingest rejected: %+v", report)
	}
	at := now.Add(time.Minute) // 12:01 -> 1m window contains bucket 12:00
	window := slo.EvaluateWindow(store, at, time.Minute, 0.5)
	if !window.HasTraffic || window.Total != 100 || window.Good != 75 || window.Errors != 25 {
		t.Fatalf("unexpected counts: %+v", window)
	}
	if window.ErrorRate != 0.25 {
		t.Fatalf("ErrorRate = %v, want 0.25", window.ErrorRate)
	}
	if window.BurnRate != 0.5 {
		t.Fatalf("BurnRate = %v, want exactly 0.5", window.BurnRate)
	}

	// 99.9% SLO: 2 errors / 1000 -> error rate 0.002 -> burn ~= 2.
	store999 := slo.NewStore(slo.NewVirtualClock(now), slo.WithGrace(24*time.Hour))
	if report := store999.Ingest(now, 1000, 998); !report.Accepted {
		t.Fatalf("ingest rejected: %+v", report)
	}
	burn999 := slo.EvaluateWindow(store999, at, time.Minute, 0.999).BurnRate
	want := 0.002 / (1 - 0.999)
	if math.Abs(burn999-want) > 1e-12 || math.Abs(burn999-2) > 1e-3 {
		t.Fatalf("burn999 = %v, want ~2 (formula %v)", burn999, want)
	}

	if got := slo.BurnRateFor(0.25, 0.5); got != 0.5 {
		t.Fatalf("BurnRateFor = %v, want 0.5", got)
	}
	if got := slo.BurnRateFor(0.5, 1.0); got != 0 {
		t.Fatalf("target>=1 must be denominator-protected, got %v", got)
	}
	if got := slo.ErrorRateFor(0, 9); got != 0 {
		t.Fatalf("ErrorRateFor zero total = %v, want 0", got)
	}
}

func TestWindowOverlapBoundaries(t *testing.T) {
	base := utcDate(2026, 1, 15, 12, 0)
	clock := slo.NewVirtualClock(base)
	store := slo.NewStore(clock, slo.WithGrace(24*time.Hour))
	for offset, total := range map[int]int64{0: 100, 1: 200, 2: 300, 3: 400, 4: 500} {
		if report := store.Ingest(base.Add(time.Duration(offset)*time.Minute), total, total); !report.Accepted {
			t.Fatalf("ingest offset %d rejected: %+v", offset, report)
		}
	}

	// now=12:05, W=5m -> exactly buckets B0..B4.
	full := slo.EvaluateWindow(store, base.Add(5*time.Minute), 5*time.Minute, 0.5)
	if full.Buckets != 5 || full.Total != 1500 || full.Good != 1500 {
		t.Fatalf("5m window at boundary: buckets=%d total=%d good=%d", full.Buckets, full.Total, full.Good)
	}

	// W=4m at 12:05 -> [12:01,12:05); B0 ends exactly at start and is
	// excluded (half-open overlap); B1..B4 contribute.
	shorter := slo.EvaluateWindow(store, base.Add(5*time.Minute), 4*time.Minute, 0.5)
	if shorter.Buckets != 4 || shorter.Total != 1400 {
		t.Fatalf("4m window: buckets=%d total=%d, want 4/1400", shorter.Buckets, shorter.Total)
	}

	// now=12:04, W=5m -> B4 starts exactly at end and is excluded.
	early := slo.EvaluateWindow(store, base.Add(4*time.Minute), 5*time.Minute, 0.5)
	if early.Buckets != 4 || early.Total != 1000 {
		t.Fatalf("window ending at B4 start: buckets=%d total=%d, want 4/1000", early.Buckets, early.Total)
	}
}

func TestGraceBoundaryLateMergeAndRecompute(t *testing.T) {
	base := utcDate(2026, 1, 15, 10, 0)

	// Arrival exactly at bucketStart+grace is accepted (inclusive).
	clock := slo.NewVirtualClock(base)
	store := slo.NewStore(clock) // default 5m grace
	if report := store.Ingest(base, 100, 100); !report.Accepted {
		t.Fatalf("initial ingest rejected: %+v", report)
	}
	clock.Advance(5 * time.Minute)
	if report := store.Ingest(base, 10, 10); !report.Accepted || report.Late != true {
		t.Fatalf("arrival exactly at grace must merge as late: %+v", report)
	}
	if bucket := store.Bucket(base); bucket == nil || bucket.Total != 110 || bucket.Good != 110 {
		t.Fatalf("grace-boundary merge wrong: %+v", bucket)
	}

	// One second beyond grace is dropped and counted.
	expiredClock := slo.NewVirtualClock(base)
	expiredStore := slo.NewStore(expiredClock)
	expiredClock.Advance(5*time.Minute + time.Second)
	report := expiredStore.Ingest(base, 7, 3)
	if report.Accepted || report.Reason != slo.DropExpired {
		t.Fatalf("point past grace must be dropped expired: %+v", report)
	}
	metrics := expiredStore.Metrics()
	if metrics.PointsDroppedExpired != 1 || metrics.EventsDroppedExpired != 7 {
		t.Fatalf("drop metrics wrong: %+v", metrics)
	}
	if bucket := expiredStore.Bucket(base); bucket != nil {
		t.Fatalf("expired point must not create a bucket: %+v", bucket)
	}

	// Out-of-order delayed point merges into the correct historical bucket
	// and the window recomputation reflects the backfilled counts.
	lateClock := slo.NewVirtualClock(base)
	lateStore := slo.NewStore(lateClock)
	lateStore.Ingest(base, 100, 100)
	lateClock.Advance(3 * time.Minute)
	late := lateStore.Ingest(base.Add(30*time.Second), 50, 0) // ts truncates to base minute
	if !late.Accepted || !late.Late || !late.Bucket.Equal(base) {
		t.Fatalf("delayed point must merge into B0: %+v", late)
	}
	bucket := lateStore.Bucket(base)
	if bucket == nil || bucket.Total != 150 || bucket.Good != 100 {
		t.Fatalf("backfilled bucket wrong: %+v", bucket)
	}
	lateMetrics := lateStore.Metrics()
	if lateMetrics.PointsLate != 1 || lateMetrics.PointsAccepted != 2 || lateMetrics.PointsDroppedExpired != 0 {
		t.Fatalf("late metrics wrong: %+v", lateMetrics)
	}
	recomputed := slo.EvaluateWindow(lateStore, base.Add(5*time.Minute), 5*time.Minute, 0.5)
	if recomputed.Total != 150 || recomputed.Errors != 50 {
		t.Fatalf("recompute counts wrong: %+v", recomputed)
	}
	if math.Abs(recomputed.BurnRate-2.0/3.0) > 1e-12 {
		t.Fatalf("recomputed burn = %v, want 2/3", recomputed.BurnRate)
	}

	// Invalid counts are rejected and counted separately.
	invalid := lateStore.Ingest(base.Add(10*time.Minute), 10, 20)
	if invalid.Accepted || invalid.Reason != slo.DropInvalid {
		t.Fatalf("good>total must be invalid: %+v", invalid)
	}
	if lateStore.Metrics().PointsDroppedInvalid != 1 {
		t.Fatalf("invalid drop metric not incremented: %+v", lateStore.Metrics())
	}
}

func TestCrossDayAndCrossMonthWindowSliding(t *testing.T) {
	evalClock := slo.NewVirtualClock(utcDate(2026, 2, 2, 0, 0))
	store := slo.NewStore(evalClock, slo.WithGrace(30*24*time.Hour), slo.WithRingCapacity(20000))

	jan29 := utcDate(2026, 1, 29, 0, 0)        // marker A
	jan31_2300 := utcDate(2026, 1, 31, 23, 0)  // marker B
	jan31_2359 := utcDate(2026, 1, 31, 23, 59) // marker E
	feb1_0000 := utcDate(2026, 2, 1, 0, 0)     // marker C (cross-month)
	feb1_0600 := utcDate(2026, 2, 1, 6, 0)     // marker D
	markers := []struct {
		minute time.Time
		total  int64
	}{
		{jan29, 1000},
		{jan31_2300, 2000},
		{jan31_2359, 5000},
		{feb1_0000, 3000},
		{feb1_0600, 4000},
	}
	for _, marker := range markers {
		if report := store.Ingest(marker.minute, marker.total, 0); !report.Accepted {
			t.Fatalf("marker %v rejected: %+v", marker.minute, report)
		}
	}

	// 1h window across the day boundary at 2026-02-01 00:01:
	// [2026-01-31 23:01, 2026-02-01 00:01). The 23:00 bucket ends exactly
	// at the start and is excluded; 23:59 and 00:00 contribute.
	oneHour := slo.EvaluateWindow(store, utcDate(2026, 2, 1, 0, 1), time.Hour, 0.999)
	if oneHour.Total != 8000 {
		t.Fatalf("cross-day 1h total = %d, want 8000 (E+C)", oneHour.Total)
	}

	// 6h window at 00:30 -> [18:30, 00:30): B(23:00)+E(23:59)+C(00:00).
	sixAt0030 := slo.EvaluateWindow(store, utcDate(2026, 2, 1, 0, 30), 6*time.Hour, 0.999)
	if sixAt0030.Total != 10000 {
		t.Fatalf("6h@00:30 total = %d, want 10000 (B+E+C)", sixAt0030.Total)
	}

	// At exactly 06:00 the D bucket starts at the query end and is
	// excluded; C (00:00) still overlaps [00:00,06:00).
	sixAt0600 := slo.EvaluateWindow(store, feb1_0600, 6*time.Hour, 0.999)
	if sixAt0600.Total != 3000 {
		t.Fatalf("6h@06:00 total = %d, want 3000 (C only)", sixAt0600.Total)
	}

	// At 06:30 the window slides to [00:30,06:30): B and C aged out,
	// only D remains.
	sixAt0630 := slo.EvaluateWindow(store, utcDate(2026, 2, 1, 6, 30), 6*time.Hour, 0.999)
	if sixAt0630.Total != 4000 {
		t.Fatalf("6h@06:30 total = %d, want 4000 (D only)", sixAt0630.Total)
	}

	// 3d window at 2026-02-01 00:00 -> [2026-01-29 00:00, 2026-02-01 00:00):
	// A sits exactly at the start and is included; C starts at the end
	// and is excluded; B and E (Jan 31 evening) are inside. January has
	// 31 days, so duration arithmetic crosses the month boundary.
	threeDayAtFeb1 := slo.EvaluateWindow(store, feb1_0000, 72*time.Hour, 0.999)
	if threeDayAtFeb1.Total != 8000 {
		t.Fatalf("3d@Feb1 00:00 total = %d, want 8000 (A+B+E)", threeDayAtFeb1.Total)
	}

	// One day later the 3d window is [Jan30, Feb2): A aged out; B, E, C, D
	// all contribute (E=23:59 inside).
	threeDayAtFeb2 := slo.EvaluateWindow(store, utcDate(2026, 2, 2, 0, 0), 72*time.Hour, 0.999)
	if threeDayAtFeb2.Total != 14000 {
		t.Fatalf("3d@Feb2 total = %d, want 14000 (B+E+C+D)", threeDayAtFeb2.Total)
	}
}

func TestRingBufferWrapEviction(t *testing.T) {
	base := utcDate(2026, 1, 1, 0, 0)
	clock := slo.NewVirtualClock(base)
	store := slo.NewStore(clock, slo.WithRingCapacity(3), slo.WithGrace(24*time.Hour))

	m0 := base
	m3 := base.Add(3 * time.Minute) // unix-minute key differs by 3 -> same slot
	if report := store.Ingest(m0, 10, 10); !report.Accepted {
		t.Fatalf("ingest m0: %+v", report)
	}
	if report := store.Ingest(m3, 20, 20); !report.Accepted {
		t.Fatalf("ingest m3: %+v", report)
	}
	if bucket := store.Bucket(m0); bucket != nil {
		t.Fatalf("aliased slot must evict m0, still got %+v", bucket)
	}
	bucket := store.Bucket(m3)
	if bucket == nil || bucket.Total != 20 {
		t.Fatalf("m3 bucket wrong: %+v", bucket)
	}
	if snapshot := store.Snapshot(); len(snapshot) != 1 {
		t.Fatalf("snapshot should hold 1 live bucket, got %d", len(snapshot))
	}
	if store.Metrics().BucketsEvicted != 1 {
		t.Fatalf("BucketsEvicted = %d, want 1", store.Metrics().BucketsEvicted)
	}

	// Repeated points for the same minute merge into the same slot.
	if report := store.Ingest(m3, 5, 5); !report.Accepted {
		t.Fatalf("merge ingest: %+v", report)
	}
	if bucket := store.Bucket(m3); bucket == nil || bucket.Total != 25 {
		t.Fatalf("same-minute merge wrong: %+v", bucket)
	}
}
