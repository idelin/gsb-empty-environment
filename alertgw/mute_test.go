package alertgw_test

import (
	"context"
	"testing"
	"time"

	"prescreen.local/ps-9e13c27f6b/alertgw"
)

func atClock(hour, min int) time.Time {
	return time.Date(2026, 12, 3, hour, min, 0, 0, time.UTC)
}

func TestMuteIntervalDailyRanges(t *testing.T) {
	day := alertgw.MuteInterval{Name: "work-hours", StartMinute: 9 * 60, EndMinute: 18 * 60}
	if !day.ActiveAt(atClock(12, 0)) {
		t.Fatal("12:00 must be inside 09:00-18:00")
	}
	if day.ActiveAt(atClock(8, 59)) {
		t.Fatal("08:59 must be outside")
	}
	if day.ActiveAt(atClock(18, 0)) {
		t.Fatal("end boundary 18:00 is exclusive")
	}
	if end := day.NextEnd(atClock(12, 0)); end != atClock(18, 0) {
		t.Fatalf("NextEnd = %v, want 18:00", end)
	}

	overnight := alertgw.MuteInterval{Name: "night", StartMinute: 22 * 60, EndMinute: 6 * 60}
	for _, tc := range []struct {
		h, m int
		want bool
	}{
		{22, 0, true}, {23, 30, true}, {0, 0, true}, {3, 0, true}, {5, 59, true},
		{6, 0, false}, {12, 0, false}, {21, 59, false},
	} {
		if got := overnight.ActiveAt(atClock(tc.h, tc.m)); got != tc.want {
			t.Errorf("overnight %02d:%02d active=%v want %v", tc.h, tc.m, got, tc.want)
		}
	}
	if end := overnight.NextEnd(atClock(23, 0)); end != atClock(6, 0).Add(24*time.Hour) {
		t.Fatalf("overnight evening NextEnd = %v, want next day 06:00", end)
	}
	if end := overnight.NextEnd(atClock(3, 0)); end != atClock(6, 0) {
		t.Fatalf("overnight morning NextEnd = %v, want same day 06:00", end)
	}
}

func TestMuteIntervalWeekdaysOvernight(t *testing.T) {
	// Friday 22:00 through Saturday 06:00.
	friNight := alertgw.MuteInterval{
		Name:        "fri-night",
		Weekdays:    []time.Weekday{time.Friday},
		StartMinute: 22 * 60,
		EndMinute:   6 * 60,
	}
	fri23 := time.Date(2026, 12, 4, 23, 0, 0, 0, time.UTC) // Friday
	sat02 := time.Date(2026, 12, 5, 2, 0, 0, 0, time.UTC)  // Saturday
	sun02 := time.Date(2026, 12, 6, 2, 0, 0, 0, time.UTC)  // Sunday
	friNoon := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	if !friNight.ActiveAt(fri23) || !friNight.ActiveAt(sat02) {
		t.Fatal("Friday night window must cover Friday evening and Saturday early morning")
	}
	if friNight.ActiveAt(sun02) {
		t.Fatal("Sunday early morning must not belong to Friday's overnight window")
	}
	if friNight.ActiveAt(friNoon) {
		t.Fatal("Friday noon is outside the nightly range")
	}
}

func TestMuteIntervalAbsoluteWindow(t *testing.T) {
	base := simBase()
	mi := alertgw.MuteInterval{Windows: []alertgw.TimeWindow{{Start: base.Add(5 * time.Second), End: base.Add(40 * time.Second)}}}
	if mi.ActiveAt(base) {
		t.Fatal("before window")
	}
	if !mi.ActiveAt(base.Add(10 * time.Second)) {
		t.Fatal("inside window")
	}
	if mi.ActiveAt(base.Add(40 * time.Second)) {
		t.Fatal("end exclusive")
	}
	if end := alertgw.EarliestMuteEnd([]alertgw.MuteInterval{mi}, base.Add(10*time.Second)); end != base.Add(40*time.Second) {
		t.Fatalf("EarliestMuteEnd=%v", end)
	}
}

func mutedTree(mutes []alertgw.MuteInterval) *alertgw.Route {
	return &alertgw.Route{
		Name:     "root",
		Receiver: "quiet",
		GroupBy:  []string{"alertname"},
		Timing: alertgw.TimingConfig{
			GroupWait:      10 * time.Second,
			GroupInterval:  5 * time.Second,
			RepeatInterval: 100 * time.Second,
		},
		MuteIntervals: mutes,
	}
}

func TestMuteDefersNotificationUntilWindowEnd(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	window := alertgw.MuteInterval{Name: "maint", Windows: []alertgw.TimeWindow{
		{Start: base.Add(5 * time.Second), End: base.Add(40 * time.Second)},
	}}
	d := alertgw.NewDispatcher(mutedTree([]alertgw.MuteInterval{window}), clock, rec)

	d.Ingest(firingAlert("A", "QuietAlert", nil, base))

	clock.Set(base.Add(9 * time.Second))
	d.Tick(context.Background())
	if rec.Count() != 0 {
		t.Fatal("nothing should send before group_wait deadline")
	}

	clock.Set(base.Add(10 * time.Second)) // deadline falls inside mute
	d.Tick(context.Background())
	if rec.Count() != 0 {
		t.Fatal("non-urgent notification must be postponed while muted")
	}

	clock.Set(base.Add(39 * time.Second))
	d.Tick(context.Background())
	if rec.Count() != 0 {
		t.Fatal("still inside mute window at 39s")
	}

	clock.Set(base.Add(40 * time.Second)) // mute lifts exactly at boundary
	d.Tick(context.Background())
	if rec.Count() != 1 {
		t.Fatalf("buffered notification must flush when mute ends, count=%d", rec.Count())
	}
	n := rec.Notifications()[0]
	if off := int(n.At.Sub(base) / time.Second); off != 40 {
		t.Fatalf("flush at offset %d, want 40", off)
	}
	if len(n.Alerts) != 1 || n.Alerts[0].Fingerprint != "A" {
		t.Fatal("mute deferral must preserve group state")
	}
	if n.Reason != alertgw.ReasonInitial {
		t.Fatalf("postponed first batch keeps initial reason, got %s", n.Reason)
	}
}

func TestMuteUrgentBypasses(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	window := alertgw.MuteInterval{Windows: []alertgw.TimeWindow{
		{Start: base.Add(0), End: base.Add(60 * time.Second)},
	}}
	d := alertgw.NewDispatcher(mutedTree([]alertgw.MuteInterval{window}), clock, rec)

	urgent := firingAlert("U", "UrgentAlert", map[string]string{"severity": "critical"}, base)
	normal := firingAlert("N", "NormalAlert", map[string]string{"severity": "warning"}, base)
	d.Ingest(urgent)
	d.Ingest(normal)

	clock.Set(base.Add(10 * time.Second))
	d.Tick(context.Background())

	notes := rec.Notifications()
	if len(notes) != 1 {
		t.Fatalf("only urgent batch should bypass mute, got %d notes", len(notes))
	}
	if notes[0].Receiver != "quiet" || !notes[0].Urgent {
		t.Fatalf("expected urgent notification, got %+v", notes[0])
	}
	if notes[0].GroupKey != "alertname=UrgentAlert" {
		t.Fatalf("wrong group delivered: %s", notes[0].GroupKey)
	}

	// The normal group is still parked with its initial batch intact.
	views := d.GroupViews()
	found := false
	for _, v := range views {
		if v.ID.GroupKey == "alertname=NormalAlert" {
			found = true
			if v.Sends != 0 || v.Closed {
				t.Fatalf("normal group should remain unsent, view=%+v", v)
			}
		}
	}
	if !found {
		t.Fatal("normal group view missing")
	}
}

func TestDynamicMuteCheckerToggle(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	muted := true
	d := alertgw.NewDispatcher(mutedTree(nil), clock, rec,
		alertgw.WithMuteChecker(func(alertgw.GroupID, time.Time) bool { return muted }),
		alertgw.WithMutePollInterval(time.Second))

	d.Ingest(firingAlert("A", "Dynamic", nil, base))

	clock.Set(base.Add(10 * time.Second))
	d.Tick(context.Background())
	if rec.Count() != 0 {
		t.Fatal("dynamic mute checker must defer while muted=true")
	}

	muted = false
	clock.Set(base.Add(11 * time.Second))
	d.Tick(context.Background())
	if rec.Count() != 1 {
		t.Fatalf("notification should flush after dynamic unmute, count=%d", rec.Count())
	}
	if off := int(rec.Notifications()[0].At.Sub(base) / time.Second); off != 11 {
		t.Fatalf("flush offset=%d want 11", off)
	}
}
