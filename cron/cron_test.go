package cron

import (
	"testing"
	"time"
)

func mustSchedule(t *testing.T, expr string, loc *time.Location, gap GapPolicy) *Schedule {
	t.Helper()
	schedule, err := NewSchedule(expr, loc, gap)
	if err != nil {
		t.Fatalf("NewSchedule(%q): unexpected error: %v", expr, err)
	}
	return schedule
}

func utcDate(year int, month time.Month, day, hour, minute int) time.Time {
	return time.Date(year, month, day, hour, minute, 0, 0, time.UTC)
}

func collectNext(t *testing.T, schedule *Schedule, from time.Time, n int) []time.Time {
	t.Helper()
	out := make([]time.Time, 0, n)
	current := from
	for i := 0; i < n; i++ {
		next, ok := schedule.Next(current)
		if !ok {
			t.Fatalf("Next(%s) returned ok=false at iteration %d", current, i)
		}
		out = append(out, next)
		current = next
	}
	return out
}

func TestParseInvalidExpressions(t *testing.T) {
	invalid := []string{
		"",
		"   ",
		"* * * *",       // 4 fields
		"* * * * * *",   // 6 fields
		"61 * * * *",    // minute out of range
		"* 24 * * *",    // hour out of range
		"* * 32 * *",    // dom out of range
		"* * * 13 *",    // month out of range
		"* * * * 8",     // dow out of range
		"a * * * *",     // non-numeric minute
		"*/0 * * * *",   // zero step
		"5-3 * * * *",   // reversed range
		"0 0 L-abc * *", // bad L offset
		"0 0 * * FOO",   // unknown weekday name
		"0 0 * * 5#9",   // bad nth occurrence
		"0 0 1- * *",    // malformed range
	}
	for _, expr := range invalid {
		if _, err := Parse(expr); err == nil {
			t.Errorf("Parse(%q) expected error, got nil", expr)
		}
	}
}

func TestParseValidForms(t *testing.T) {
	valid := []string{
		"* * * * *",
		"*/15 */2 1,15 JAN-JUN MON-FRI",
		"0 0 L * *",
		"0 0 L-1 * *",
		"0 10 * * FRI#3",
		"0 0 ? * 7",
		"30 3 31 DEC SUN",
		"0-30/10 9-17/2 * * 1-5",
	}
	for _, expr := range valid {
		if _, err := Parse(expr); err != nil {
			t.Errorf("Parse(%q) unexpected error: %v", expr, err)
		}
	}
}

func TestNextEveryMinuteIsStrict(t *testing.T) {
	schedule := mustSchedule(t, "* * * * *", time.UTC, GapSkip)

	got, ok := schedule.Next(utcDate(2026, 6, 15, 10, 0))
	if !ok || !got.Equal(utcDate(2026, 6, 15, 10, 1)) {
		t.Fatalf("Next(at minute boundary) = %v, ok=%v; want 10:01", got, ok)
	}

	after := utcDate(2026, 6, 15, 10, 0).Add(30 * time.Second)
	got, ok = schedule.Next(after)
	if !ok || !got.Equal(utcDate(2026, 6, 15, 10, 1)) {
		t.Fatalf("Next(10:00:30) = %v, ok=%v; want 10:01:00", got, ok)
	}
}

func TestStepAndRanges(t *testing.T) {
	cases := []struct {
		expr string
		from time.Time
		want time.Time
	}{
		{"*/15 * * * *", utcDate(2026, 6, 15, 10, 0), utcDate(2026, 6, 15, 10, 15)},
		{"0-30/10 * * * *", utcDate(2026, 6, 15, 10, 5), utcDate(2026, 6, 15, 10, 10)},
		{"5-45/10 * * * *", utcDate(2026, 6, 15, 10, 0), utcDate(2026, 6, 15, 10, 5)},
		{"0 9 * * 1-5", utcDate(2026, 6, 19, 9, 0), utcDate(2026, 6, 22, 9, 0)}, // Friday 09:00 -> next Monday
	}
	for _, tc := range cases {
		schedule := mustSchedule(t, tc.expr, time.UTC, GapSkip)
		got, ok := schedule.Next(tc.from)
		if !ok || !got.Equal(tc.want) {
			t.Errorf("%s Next(%s) = %v ok=%v; want %s", tc.expr, tc.from, got, ok, tc.want)
		}
	}
}

func TestLeapDayFebruary29(t *testing.T) {
	schedule := mustSchedule(t, "0 0 29 2 *", time.UTC, GapSkip)

	// 2026 is not a leap year; next Feb 29 is 2028.
	got := collectNext(t, schedule, utcDate(2026, 1, 1, 0, 0), 2)
	want := []time.Time{
		utcDate(2028, time.February, 29, 0, 0),
		utcDate(2032, time.February, 29, 0, 0),
	}
	for i := range want {
		if !got[i].Equal(want[i]) {
			t.Fatalf("sequence[%d] = %s; want %s (full=%v)", i, got[i], want[i], got)
		}
	}

	// 2100 is a century year NOT divisible by 400 -> not leap; gap is 8 years.
	next2099, ok := schedule.Next(utcDate(2099, 1, 1, 0, 0))
	if !ok || !next2099.Equal(utcDate(2104, time.February, 29, 0, 0)) {
		t.Fatalf("Next from 2099 = %v ok=%v; want 2104-02-29", next2099, ok)
	}

	// 2000 is divisible by 400 -> leap.
	next2000, ok := schedule.Next(utcDate(1999, 1, 1, 0, 0))
	if !ok || !next2000.Equal(utcDate(2000, time.February, 29, 0, 0)) {
		t.Fatalf("Next from 1999 = %v ok=%v; want 2000-02-29", next2000, ok)
	}

	if daysInMonth(2100, time.February) != 28 {
		t.Fatal("2100-02 should have 28 days")
	}
	if daysInMonth(2000, time.February) != 29 {
		t.Fatal("2000-02 should have 29 days")
	}
}

func TestMonthEndModifiers(t *testing.T) {
	last := mustSchedule(t, "0 0 L * *", time.UTC, GapSkip)
	got := collectNext(t, last, utcDate(2026, 4, 10, 0, 0), 3)
	wantLast := []time.Time{
		utcDate(2026, 4, 30, 0, 0),
		utcDate(2026, 5, 31, 0, 0),
		utcDate(2026, 6, 30, 0, 0),
	}
	for i := range wantLast {
		if !got[i].Equal(wantLast[i]) {
			t.Fatalf("L sequence[%d] = %s; want %s (full=%v)", i, got[i], wantLast[i], got)
		}
	}

	minusOne := mustSchedule(t, "0 0 L-1 * *", time.UTC, GapSkip)
	got2, ok := minusOne.Next(utcDate(2026, 4, 10, 0, 0))
	if !ok || !got2.Equal(utcDate(2026, 4, 29, 0, 0)) {
		t.Fatalf("L-1 from Apr 10 = %v; want Apr 29", got2)
	}
	got2, ok = minusOne.Next(utcDate(2026, 2, 1, 0, 0))
	if !ok || !got2.Equal(utcDate(2026, 2, 27, 0, 0)) {
		t.Fatalf("L-1 from Feb 1 = %v; want Feb 27 (2026 not leap)", got2)
	}

	day31 := mustSchedule(t, "0 0 31 * *", time.UTC, GapSkip)
	got3 := collectNext(t, day31, utcDate(2026, 2, 1, 0, 0), 7)
	want31 := []time.Time{
		utcDate(2026, 3, 31, 0, 0),
		utcDate(2026, 5, 31, 0, 0),
		utcDate(2026, 7, 31, 0, 0),
		utcDate(2026, 8, 31, 0, 0),
		utcDate(2026, 10, 31, 0, 0),
		utcDate(2026, 12, 31, 0, 0),
		utcDate(2027, 1, 31, 0, 0),
	}
	for i := range want31 {
		if !got3[i].Equal(want31[i]) {
			t.Fatalf("day-31 sequence[%d] = %s; want %s (full=%v)", i, got3[i], want31[i], got3)
		}
	}
}

func TestDomDowUnionSemantics(t *testing.T) {
	union := mustSchedule(t, "0 0 13 * 5", time.UTC, GapSkip)
	got := collectNext(t, union, utcDate(2026, 3, 1, 0, 0), 7)
	want := []time.Time{
		utcDate(2026, 3, 6, 0, 0),  // Friday only
		utcDate(2026, 3, 13, 0, 0), // 13th AND Friday
		utcDate(2026, 3, 20, 0, 0), // Friday
		utcDate(2026, 3, 27, 0, 0), // Friday
		utcDate(2026, 4, 3, 0, 0),  // Friday
		utcDate(2026, 4, 10, 0, 0), // Friday
		utcDate(2026, 4, 13, 0, 0), // 13th only (Monday? no: Sunday)
	}
	for i := range want {
		if !got[i].Equal(want[i]) {
			t.Fatalf("union sequence[%d] = %s; want %s (full=%v)", i, got[i], want[i], got)
		}
	}

	spec := union.spec
	// 2026-04-13 is a Sunday and is the 13th: dom branch matches.
	apr13 := utcDate(2026, 4, 13, 0, 0)
	if !spec.dayMatches(2026, time.April, 13, apr13.Weekday()) {
		t.Error("expected 2026-04-13 to match dom=13 branch")
	}
	// 2026-03-06 is Friday the 6th: dow branch matches.
	mar6 := utcDate(2026, 3, 6, 0, 0)
	if !spec.dayMatches(2026, time.March, 6, mar6.Weekday()) {
		t.Error("expected 2026-03-06 to match Friday branch")
	}
	// 2026-03-14 is Saturday the 14th: neither branch.
	mar14 := utcDate(2026, 3, 14, 0, 0)
	if spec.dayMatches(2026, time.March, 14, mar14.Weekday()) {
		t.Error("expected 2026-03-14 not to match")
	}

	dowOnly := mustSchedule(t, "0 0 * * 5", time.UTC, GapSkip)
	mar13 := utcDate(2026, 3, 13, 0, 0)
	if !dowOnly.spec.dayMatches(2026, time.March, 13, mar13.Weekday()) {
		t.Error("dow-only should match Friday 2026-03-13")
	}
	if dowOnly.spec.dayMatches(2026, time.March, 14, mar14.Weekday()) {
		t.Error("dow-only should not match Saturday")
	}

	domOnly := mustSchedule(t, "0 0 13 * *", time.UTC, GapSkip)
	if !domOnly.spec.dayMatches(2026, time.April, 13, apr13.Weekday()) {
		t.Error("dom-only should match 13th regardless of weekday")
	}
}

func TestWeekdayAliasesAndNth(t *testing.T) {
	// 7 is Sunday, equivalent to SUN.
	for _, expr := range []string{"0 0 * * SUN", "0 0 * * 7"} {
		schedule := mustSchedule(t, expr, time.UTC, GapSkip)
		got, ok := schedule.Next(utcDate(2026, 6, 15, 0, 0)) // Monday 2026-06-15
		if !ok || !got.Equal(utcDate(2026, 6, 21, 0, 0)) {
			t.Fatalf("%s Next(2026-06-15) = %v ok=%v; want 2026-06-21 Sunday", expr, got, ok)
		}
	}

	thirdFriday := mustSchedule(t, "0 10 * * FRI#3", time.UTC, GapSkip)
	got, ok := thirdFriday.Next(utcDate(2026, 11, 1, 0, 0))
	if !ok || !got.Equal(utcDate(2026, 11, 20, 10, 0)) {
		t.Fatalf("FRI#3 Next = %v ok=%v; want 2026-11-20T10:00", got, ok)
	}

	// January 1 2027 is a Friday; the first Monday is Jan 4.
	janMonday := mustSchedule(t, "0 0 1 JAN MON", time.UTC, GapSkip)
	janSequence := collectNext(t, janMonday, utcDate(2026, 12, 1, 0, 0), 2)
	want := []time.Time{
		utcDate(2027, 1, 1, 0, 0), // dom=1 branch
		utcDate(2027, 1, 4, 0, 0), // Monday branch
	}
	for i := range want {
		if !janSequence[i].Equal(want[i]) {
			t.Fatalf("jan/monday sequence[%d] = %s; want %s (full=%v)", i, janSequence[i], want[i], janSequence)
		}
	}
}

func TestSlotsBetweenBoundaries(t *testing.T) {
	schedule := mustSchedule(t, "* * * * *", time.UTC, GapSkip)
	start := utcDate(2026, 6, 15, 10, 0)
	end := utcDate(2026, 6, 15, 10, 3)
	slots := schedule.SlotsBetween(start, end)
	want := []time.Time{
		utcDate(2026, 6, 15, 10, 1),
		utcDate(2026, 6, 15, 10, 2),
		utcDate(2026, 6, 15, 10, 3),
	}
	if len(slots) != len(want) {
		t.Fatalf("got %d slots %v; want %d", len(slots), slots, len(want))
	}
	for i := range want {
		if !slots[i].At.Equal(want[i]) {
			t.Fatalf("slot[%d] = %s; want %s", i, slots[i].At, want[i])
		}
	}

	// Empty/inverted windows.
	if got := schedule.SlotsBetween(end, start); got != nil {
		t.Fatalf("inverted window should return nil, got %v", got)
	}
	if got := schedule.SlotsBetween(start, start); len(got) != 0 {
		t.Fatalf("zero-length window should be empty (strict start), got %v", got)
	}
}
