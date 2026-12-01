package cron

import (
	"fmt"
	"testing"
	"time"
)

func loadZone(t *testing.T, name string) *time.Location {
	t.Helper()
	loc, err := time.LoadLocation(name)
	if err != nil {
		t.Fatalf("LoadLocation(%s): %v", name, err)
	}
	return loc
}

func slotAts(slots []Slot) []time.Time {
	out := make([]time.Time, len(slots))
	for i, slot := range slots {
		out[i] = slot.At
	}
	return out
}

func TestDSTFallBackRepeatedMinuteFiresOnce(t *testing.T) {
	ny := loadZone(t, "America/New_York")
	schedule := mustSchedule(t, "30 1 * * *", ny, GapShift)

	// 2026-11-01 is the fall-back day: at 06:00Z clocks move 02:00 EDT
	// back to 01:00 EST, so wall 01:30 occurs at 05:30Z (first) and 06:30Z
	// (second).
	windowStart, _ := time.Parse(time.RFC3339, "2026-11-01T04:00:00Z")
	windowEnd, _ := time.Parse(time.RFC3339, "2026-11-01T08:00:00Z")
	slots := schedule.SlotsBetween(windowStart, windowEnd)
	if len(slots) != 1 {
		t.Fatalf("expected exactly 1 canonical slot for ambiguous 01:30, got %d: %+v", len(slots), slots)
	}
	want := time.Date(2026, 11, 1, 5, 30, 0, 0, time.UTC)
	if !slots[0].At.Equal(want) {
		t.Fatalf("ambiguous slot At = %s; want first occurrence %s", slots[0].At, want)
	}
	if slots[0].Kind != SlotAmbiguousFirst {
		t.Fatalf("kind = %v; want SlotAmbiguousFirst", slots[0].Kind)
	}
	if wall := slots[0].At.In(ny).Format("15:04 MST"); wall != "01:30 EDT" {
		t.Fatalf("canonical wall = %s; want 01:30 EDT (first occurrence)", wall)
	}

	// Asking for the next slot after the SECOND occurrence instant must not
	// return the repeated 01:30 again; it moves to the next day.
	secondOccurrence := time.Date(2026, 11, 1, 6, 30, 0, 0, time.UTC)
	next, ok := schedule.Next(secondOccurrence)
	wantNext := time.Date(2026, 11, 2, 6, 30, 0, 0, time.UTC) // 01:30 EST
	if !ok || !next.Equal(wantNext) {
		t.Fatalf("Next(after second 01:30) = %v ok=%v; want %s", next, ok, wantNext)
	}
}

func TestDSTSpringGapShiftAndSkip(t *testing.T) {
	ny := loadZone(t, "America/New_York")
	windowStart := time.Date(2026, 3, 8, 5, 0, 0, 0, time.UTC)
	windowEnd := time.Date(2026, 3, 8, 9, 0, 0, 0, time.UTC)

	shift := mustSchedule(t, "30 2 * * *", ny, GapShift)
	slots := shift.SlotsBetween(windowStart, windowEnd)
	if len(slots) != 1 {
		t.Fatalf("GapShift: expected 1 slot, got %d: %+v", len(slots), slots)
	}
	wantShift := time.Date(2026, 3, 8, 7, 30, 0, 0, time.UTC) // 03:30 EDT
	if !slots[0].At.Equal(wantShift) {
		t.Fatalf("GapShift At = %s; want %s", slots[0].At, wantShift)
	}
	if slots[0].Kind != SlotGapShifted {
		t.Fatalf("kind = %v; want SlotGapShifted", slots[0].Kind)
	}
	if wall := slots[0].At.In(ny).Format("15:04 MST"); wall != "03:30 EDT" {
		t.Fatalf("shifted wall = %s; want 03:30 EDT", wall)
	}

	skip := mustSchedule(t, "30 2 * * *", ny, GapSkip)
	if slots := skip.SlotsBetween(windowStart, windowEnd); len(slots) != 0 {
		t.Fatalf("GapSkip: expected no slot on gap day, got %+v", slots)
	}
	next, ok := skip.Next(time.Date(2026, 3, 8, 8, 0, 0, 0, time.UTC))
	wantSkipNext := time.Date(2026, 3, 9, 6, 30, 0, 0, time.UTC) // 02:30 EDT (UTC-4 after jump)
	if !ok || !next.Equal(wantSkipNext) {
		t.Fatalf("GapSkip Next = %v ok=%v; want %s", next, ok, wantSkipNext)
	}
}

func TestDSTOtherZones(t *testing.T) {
	cases := []struct {
		zone     string
		expr     string
		windowLo string
		windowHi string
		wantAt   string
		wantKind SlotKind
	}{
		{
			"Europe/Berlin", "30 2 * * *",
			"2026-03-29T00:00:00Z", "2026-03-29T03:00:00Z",
			"2026-03-29T01:30:00Z", SlotGapShifted, // 02:30 CET gap -> 03:30 CEST = 01:30Z
		},
		{
			"Europe/Berlin", "30 2 * * *",
			"2026-10-25T00:00:00Z", "2026-10-25T02:00:00Z",
			"2026-10-25T00:30:00Z", SlotAmbiguousFirst, // 02:30 CEST first (+2)
		},
		{
			"Australia/Sydney", "30 2 * * *",
			"2026-10-03T15:00:00Z", "2026-10-03T19:00:00Z",
			"2026-10-03T16:30:00Z", SlotGapShifted, // 02:30 AEST gap -> 03:30 AEDT (+11)
		},
		{
			"Asia/Shanghai", "30 2 * * *",
			"2026-06-15T17:00:00Z", "2026-06-15T19:00:00Z",
			"2026-06-15T18:30:00Z", SlotNormal, // CST UTC+8, no DST
		},
	}
	for _, tc := range cases {
		t.Run(tc.zone+"/"+tc.expr, func(t *testing.T) {
			loc := loadZone(t, tc.zone)
			lo, _ := time.Parse(time.RFC3339, tc.windowLo)
			hi, _ := time.Parse(time.RFC3339, tc.windowHi)
			want, _ := time.Parse(time.RFC3339, tc.wantAt)
			schedule := mustSchedule(t, tc.expr, loc, GapShift)
			slots := schedule.SlotsBetween(lo, hi)
			if len(slots) != 1 {
				t.Fatalf("expected 1 slot, got %d: %+v", len(slots), slots)
			}
			if !slots[0].At.Equal(want) {
				t.Fatalf("At = %s; want %s", slots[0].At, want)
			}
			if slots[0].Kind != tc.wantKind {
				t.Fatalf("kind = %v; want %v", slots[0].Kind, tc.wantKind)
			}
		})
	}
}

// bruteReferenceSlots is an independent implementation used by the
// differential test: it walks every UTC minute in a widened window, renders
// it in the zone, collects matching wall keys, and canonicalises each key to
// its earliest observed instant (fall-back first occurrence). Missing gap
// keys never appear and are therefore skipped (GapSkip semantics).
func bruteReferenceSlots(t *testing.T, spec *Spec, loc *time.Location, start, end time.Time) []time.Time {
	t.Helper()
	scanStart := start.Add(-36 * time.Hour).Truncate(time.Minute)
	scanEnd := end.Add(36 * time.Hour)
	type wallKey struct {
		y        int
		m        time.Month
		d, h, mi int
	}
	first := make(map[wallKey]time.Time)
	for u := scanStart; !u.After(scanEnd); u = u.Add(time.Minute) {
		lu := u.In(loc)
		if spec.matchesCivil(lu.Year(), lu.Month(), lu.Day(), lu.Hour(), lu.Minute(), lu.Weekday()) {
			key := wallKey{lu.Year(), lu.Month(), lu.Day(), lu.Hour(), lu.Minute()}
			if existing, ok := first[key]; !ok || u.Before(existing) {
				first[key] = u.UTC()
			}
		}
	}
	var out []time.Time
	for _, at := range first {
		if at.After(start) && !at.After(end) {
			out = append(out, at)
		}
	}
	return sortTimes(out)
}

func sortTimes(in []time.Time) []time.Time {
	out := append([]time.Time(nil), in...)
	for i := 1; i < len(out); i++ {
		for j := i; j > 0 && out[j].Before(out[j-1]); j-- {
			out[j], out[j-1] = out[j-1], out[j]
		}
	}
	return out
}

func TestSlotsBetweenDifferentialAgainstBruteScan(t *testing.T) {
	windows := []struct {
		zone        string
		start       string
		end         string
		expressions []string
	}{
		{"America/New_York", "2026-03-06T00:00:00Z", "2026-03-10T00:00:00Z", []string{"* * * * *", "*/17 * * * *", "0 0 * * *", "30 1 * * *", "0 2 * * *"}},
		{"America/New_York", "2026-10-30T00:00:00Z", "2026-11-03T00:00:00Z", []string{"* * * * *", "*/17 * * * *", "0 0 * * *", "30 1 * * *", "0 2 * * *"}},
		{"Europe/Berlin", "2026-03-27T00:00:00Z", "2026-03-31T00:00:00Z", []string{"* * * * *", "*/17 * * * *", "30 2 * * *"}},
		{"Europe/Berlin", "2026-10-23T00:00:00Z", "2026-10-27T00:00:00Z", []string{"* * * * *", "*/17 * * * *", "30 2 * * *"}},
		{"Australia/Sydney", "2026-10-02T00:00:00Z", "2026-10-06T00:00:00Z", []string{"* * * * *", "*/17 * * * *", "30 2 * * *"}},
		{"Asia/Shanghai", "2026-06-01T00:00:00Z", "2026-06-05T00:00:00Z", []string{"* * * * *", "*/17 * * * *", "30 2 * * *"}},
	}

	for _, w := range windows {
		loc := loadZone(t, w.zone)
		start, _ := time.Parse(time.RFC3339, w.start)
		end, _ := time.Parse(time.RFC3339, w.end)
		for _, expr := range w.expressions {
			name := fmt.Sprintf("%s/%s/%s..%s", w.zone, expr, w.start[5:10], w.end[5:10])
			t.Run(name, func(t *testing.T) {
				// GapSkip production must equal the independent brute scan.
				skip := mustSchedule(t, expr, loc, GapSkip)
				got := slotAts(skip.SlotsBetween(start, end))
				want := bruteReferenceSlots(t, skip.spec, loc, start, end)
				if !timesEqual(got, want) {
					t.Fatalf("GapSkip mismatch:\n got=%v\nwant=%v", got, want)
				}

				// GapShift output: same invariants plus uniqueness and bounds.
				shift := mustSchedule(t, expr, loc, GapShift)
				slots := shift.SlotsBetween(start, end)
				ats := slotAts(slots)
				if !timesSortedUnique(ats) {
					t.Fatalf("GapShift slots not sorted/unique: %v", ats)
				}
				for _, at := range ats {
					if !at.After(start) || at.After(end) {
						t.Fatalf("slot %s outside window (%s,%s]", at, start, end)
					}
				}
				// Every non-shifted slot must render to a cron-matching wall minute.
				for _, slot := range slots {
					if slot.Kind == SlotGapShifted {
						continue
					}
					lu := slot.At.In(loc)
					if !shift.spec.matchesCivil(lu.Year(), lu.Month(), lu.Day(), lu.Hour(), lu.Minute(), lu.Weekday()) {
						t.Fatalf("slot %s (kind=%v) wall %s does not match %q", slot.At, slot.Kind, lu.Format("2006-01-02 15:04"), expr)
					}
				}
				// Shift mode never produces fewer slots than skip mode.
				if len(ats) < len(got) {
					t.Fatalf("GapShift produced %d slots vs GapSkip %d", len(ats), len(got))
				}
			})
		}
	}
}

func timesEqual(a, b []time.Time) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if !a[i].Equal(b[i]) {
			return false
		}
	}
	return true
}

func timesSortedUnique(ts []time.Time) bool {
	for i := 1; i < len(ts); i++ {
		if !ts[i].After(ts[i-1]) {
			return false
		}
	}
	return true
}
