package alertgw_test

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-9e13c27f6b/alertgw"
)

func timingTree(groupBy []string, gw, gi, ri time.Duration) *alertgw.Route {
	return &alertgw.Route{
		Name:     "root",
		Receiver: "r1",
		GroupBy:  groupBy,
		Timing: alertgw.TimingConfig{
			GroupWait:      gw,
			GroupInterval:  gi,
			RepeatInterval: ri,
		},
	}
}

func TestGroupWaitBatchesWindow(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	d := alertgw.NewDispatcher(timingTree([]string{"alertname"}, 10*time.Second, 30*time.Second, 120*time.Second), clock, rec)

	events := map[int]func(time.Time, *alertgw.Dispatcher){
		0: func(now time.Time, d *alertgw.Dispatcher) {
			d.Ingest(firingAlert("A", "Batch", map[string]string{"instance": "a"}, now))
		},
		5: func(now time.Time, d *alertgw.Dispatcher) {
			d.Ingest(firingAlert("B", "Batch", map[string]string{"instance": "b"}, now))
		},
	}
	driveSeconds(t, d, clock, base, 12, events)

	notes := rec.ByGroup("r1", "alertname=Batch")
	if len(notes) != 1 {
		t.Fatalf("expected exactly 1 batched initial notification, got %d", len(notes))
	}
	n := notes[0]
	if off := int(n.At.Sub(base) / time.Second); off != 10 {
		t.Fatalf("first notification at offset %d, want 10", off)
	}
	if n.Reason != alertgw.ReasonInitial {
		t.Fatalf("reason=%s want initial", n.Reason)
	}
	if got := []string{n.Alerts[0].Fingerprint, n.Alerts[1].Fingerprint}; !equalStrings(got, []string{"A", "B"}) {
		t.Fatalf("batch should contain sorted fingerprints [A B], got %v", got)
	}
	if len(n.Changes) != 2 {
		t.Fatalf("initial batch should audit both additions, got %d changes", len(n.Changes))
	}
}

func TestGroupIntervalAggregatesChanges(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	d := alertgw.NewDispatcher(timingTree([]string{"alertname"}, 10*time.Second, 5*time.Second, 100*time.Second), clock, rec)

	events := map[int]func(time.Time, *alertgw.Dispatcher){
		0: func(now time.Time, d *alertgw.Dispatcher) {
			d.Ingest(firingAlert("A", "Stream", nil, now))
		},
		12: func(now time.Time, d *alertgw.Dispatcher) {
			a := firingAlert("A", "Stream", map[string]string{"note": "one"}, now)
			a.Annotations = alertgw.LabelSet{"summary": "first update"}
			d.Ingest(a)
		},
		14: func(now time.Time, d *alertgw.Dispatcher) {
			a := firingAlert("A", "Stream", map[string]string{"note": "two"}, now)
			a.Annotations = alertgw.LabelSet{"summary": "second update"}
			d.Ingest(a)
		},
	}
	driveSeconds(t, d, clock, base, 120, events)

	notes := rec.ByGroup("r1", "alertname=Stream")
	want := []wantNote{
		{offset: 10, reason: alertgw.ReasonInitial, fingerprints: []string{"A"}},
		{offset: 17, reason: alertgw.ReasonUpdate, fingerprints: []string{"A"}},
		{offset: 117, reason: alertgw.ReasonRepeat, fingerprints: []string{"A"}},
	}
	assertTimeline(t, rec, base, "r1", "alertname=Stream", want)

	update := notes[1]
	if len(update.Changes) != 2 {
		t.Fatalf("aggregation window should merge both updates, got %d changes", len(update.Changes))
	}
	for _, ch := range update.Changes {
		if ch.Kind != alertgw.ChangeUpdated {
			t.Fatalf("expected updated change, got %s", ch.Kind)
		}
	}
}

func TestRepeatIntervalCadence(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	d := alertgw.NewDispatcher(timingTree([]string{"alertname"}, 10*time.Second, 30*time.Second, 20*time.Second), clock, rec)

	events := map[int]func(time.Time, *alertgw.Dispatcher){
		0: func(now time.Time, d *alertgw.Dispatcher) {
			d.Ingest(firingAlert("A", "RepeatMe", nil, now))
		},
	}
	driveSeconds(t, d, clock, base, 55, events)

	notes := rec.ByGroup("r1", "alertname=RepeatMe")
	if len(notes) != 3 {
		t.Fatalf("expected initial + 2 repeats, got %d: %s", len(notes), formatNotes(notes, base))
	}
	wantOffsets := []int{10, 30, 50}
	for i, want := range wantOffsets {
		if got := int(notes[i].At.Sub(base) / time.Second); got != want {
			t.Errorf("note %d offset=%d want %d (reason=%s)", i, got, want, notes[i].Reason)
		}
	}
	if notes[1].Reason != alertgw.ReasonRepeat || notes[2].Reason != alertgw.ReasonRepeat {
		t.Fatalf("later notes must be repeats: %s %s", notes[1].Reason, notes[2].Reason)
	}
}

func TestAllResolvedDrainsAndRefireReopens(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	d := alertgw.NewDispatcher(timingTree([]string{"alertname"}, 10*time.Second, 5*time.Second, 100*time.Second), clock, rec)

	events := map[int]func(time.Time, *alertgw.Dispatcher){
		0: func(now time.Time, d *alertgw.Dispatcher) {
			d.Ingest(firingAlert("A", "Flap", nil, now))
		},
		15: func(now time.Time, d *alertgw.Dispatcher) {
			d.Ingest(resolvedAlert("A", "Flap", nil, now))
		},
		25: func(now time.Time, d *alertgw.Dispatcher) {
			d.Ingest(firingAlert("A", "Flap", nil, now))
		},
	}
	driveSeconds(t, d, clock, base, 140, events)

	want := []wantNote{
		{offset: 10, reason: alertgw.ReasonInitial, fingerprints: []string{"A"}, allResolved: false},
		{offset: 20, reason: alertgw.ReasonUpdate, fingerprints: []string{"A"}, allResolved: true},
		{offset: 35, reason: alertgw.ReasonInitial, fingerprints: []string{"A"}, allResolved: false},
		{offset: 135, reason: alertgw.ReasonRepeat, fingerprints: []string{"A"}, allResolved: false},
	}
	assertTimeline(t, rec, base, "r1", "alertname=Flap", want)

	views := d.GroupViews()
	if len(views) != 1 {
		t.Fatalf("expected one group view, got %d", len(views))
	}
	if views[0].Closed {
		t.Fatal("group should be active after re-fire cycle")
	}
}

func TestDuplicatePushesDoNotStorm(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	d := alertgw.NewDispatcher(timingTree([]string{"alertname"}, 10*time.Second, 5*time.Second, 100*time.Second), clock, rec)

	events := map[int]func(time.Time, *alertgw.Dispatcher){}
	for s := 0; s <= 30; s++ {
		offset := s
		events[offset] = func(_ time.Time, d *alertgw.Dispatcher) {
			// Stable StartsAt models repeated identical pushes from a source.
			d.Ingest(firingAlert("A", "Dup", nil, base))
		}
	}
	driveSeconds(t, d, clock, base, 30, events)

	if rec.Count() != 1 {
		t.Fatalf("identical pushes must produce exactly 1 notification, got %d", rec.Count())
	}
	n := rec.Notifications()[0]
	if off := int(n.At.Sub(base) / time.Second); off != 10 {
		t.Fatalf("duplicate pushes shifted first send to offset %d", off)
	}
}

func TestDispatcherFailedNotifyRetries(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	calls := 0
	notifier := alertgw.FuncNotifier(func(_ context.Context, n alertgw.Notification) error {
		calls++
		if calls == 1 {
			return errors.New("receiver down")
		}
		return nil
	})
	d := alertgw.NewDispatcher(timingTree([]string{"alertname"}, 1*time.Second, 1*time.Second, 10*time.Second), clock, notifier,
		alertgw.WithRetryInterval(time.Second))

	clock.Set(base)
	d.Ingest(firingAlert("A", "Retry", nil, base))
	clock.Advance(time.Second) // t=1: first attempt fails, re-arm +1s
	d.Tick(context.Background())
	clock.Advance(time.Second) // t=2: retry succeeds
	sent := d.Tick(context.Background())
	if len(sent) != 1 || sent[0].Reason != alertgw.ReasonInitial {
		t.Fatalf("expected one successful retry notification, got %d", len(sent))
	}
	if stats := d.Stats(); stats.FailedDeliveries != 1 || stats.Notifications != 1 {
		t.Fatalf("unexpected stats: %+v", stats)
	}
	if errs := d.DeliveryErrors(); len(errs) != 1 || errs[0].Err == nil {
		t.Fatalf("expected one recorded delivery error, got %+v", errs)
	}
}

func TestIngestReturnsRoutingTargets(t *testing.T) {
	root := &alertgw.Route{
		Name: "root", Receiver: "default", GroupBy: []string{"alertname"},
		Timing: alertgw.TimingConfig{GroupWait: time.Second},
		Children: []*alertgw.Route{
			{Name: "api", Receiver: "api", Matchers: []alertgw.Matcher{
				alertgw.MustNewMatcher("service", alertgw.OpEqual, "api"),
			}},
		},
	}
	clock := alertgw.NewVirtualClock(simBase())
	d := alertgw.NewDispatcher(root, clock, alertgw.NewRecordingNotifier())
	targets := d.Ingest(firingAlert("A", "X", map[string]string{"service": "api"}, clock.Now()))
	if len(targets) != 1 || targets[0].Receiver != "api" || targets[0].GroupKey != "alertname=X" {
		t.Fatalf("unexpected targets: %+v", targets)
	}
}

func TestDispatcherConcurrentIngest(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	d := alertgw.NewDispatcher(
		timingTree([]string{"alertname"}, time.Second, time.Second, time.Second), clock, rec)

	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(group int) {
			defer wg.Done()
			for i := 0; i < 50; i++ {
				fp := fmt.Sprintf("g%d-a%d", group, i)
				d.Ingest(firingAlert(fp, "Concurrent", map[string]string{"worker": fmt.Sprint(group)}, base))
				_ = d.GroupViews()
			}
		}(g)
	}
	wg.Wait()

	clock.Advance(2 * time.Second)
	d.Tick(context.Background())

	if rec.Count() != 1 {
		t.Fatalf("all 400 alerts share one group and batch into 1 notification, got %d", rec.Count())
	}
	n := rec.Notifications()[0]
	if len(n.Alerts) != 400 {
		t.Fatalf("batch should contain all 400 alerts, got %d", len(n.Alerts))
	}
}

func TestDispatcherRunStopsOnCancel(t *testing.T) {
	rec := alertgw.NewRecordingNotifier()
	d := alertgw.NewDispatcher(
		timingTree([]string{"alertname"}, time.Millisecond, time.Millisecond, time.Millisecond),
		alertgw.SystemClock{}, rec)
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- d.Run(ctx, 5*time.Millisecond) }()
	time.Sleep(40 * time.Millisecond)
	cancel()
	select {
	case err := <-done:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("Run should return context.Canceled, got %v", err)
		}
	case <-time.After(time.Second):
		t.Fatal("Run did not stop after context cancellation")
	}
}
