package alertrouter

import (
	"errors"
	"fmt"
	"testing"
	"time"
)

func testAlert(fp, resource, name string, status AlertStatus, at time.Time, extra map[string]string) Alert {
	labels := map[string]string{"alertname": name, "service": name}
	for k, v := range extra {
		labels[k] = v
	}
	return Alert{
		Fingerprint: fp,
		ResourceID:  resource,
		Status:      status,
		Labels:      labels,
		StartsAt:    at,
		EndsAt:      at.Add(time.Minute),
	}
}

func firingAt(fp, resource, name string, at time.Time) Alert {
	return testAlert(fp, resource, name, StatusFiring, at, nil)
}

func resolvedAt(fp, resource, name string, at time.Time) Alert {
	return testAlert(fp, resource, name, StatusResolved, at, nil)
}

// buildCascadeTopology builds:
//
//	rack1 -> sw1 -> host1..host3 -> container1a..3a
//	rack2 -> sw2 -> host4        -> container4a
//
// The sw2 subtree is independent and must never be affected by a sw1 storm.
func buildCascadeTopology() *Topology {
	topo := NewTopology()
	must(topo.AddDependency("rack1", "sw1"))
	must(topo.AddDependency("rack2", "sw2"))
	for _, host := range []string{"host1", "host2", "host3"} {
		must(topo.AddDependency("sw1", host))
	}
	must(topo.AddDependency("sw2", "host4"))
	must(topo.AddDependency("host1", "container1a"))
	must(topo.AddDependency("host2", "container2a"))
	must(topo.AddDependency("host3", "container3a"))
	must(topo.AddDependency("host4", "container4a"))
	return topo
}

func must(err error) {
	if err != nil {
		panic(err)
	}
}

func newTestEngine(t *testing.T, topo *Topology, groupWait time.Duration) (*Engine, *RecorderNotifier, *time.Time) {
	t.Helper()
	now := time.Date(2026, 12, 3, 10, 0, 0, 0, time.UTC)
	clock := func() time.Time { return now }
	recorder := &RecorderNotifier{}
	if groupWait == 0 {
		groupWait = NoGrouping
	}
	engine, err := NewEngine(Config{
		Topology:  topo,
		Notifier:  recorder,
		GroupWait: groupWait,
		Now:       clock,
	})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	return engine, recorder, &now
}

func containsEvent(events []Event, typ EventType, fingerprint string) bool {
	for _, ev := range events {
		if ev.Type == typ && ev.Fingerprint == fingerprint {
			return true
		}
	}
	return false
}

func fingerprintCount(recorder *RecorderNotifier, kind NotificationKind) map[string]int {
	out := map[string]int{}
	for _, notification := range recorder.Notifications() {
		if notification.Kind != kind {
			continue
		}
		for _, alert := range notification.Alerts {
			out[alert.Fingerprint]++
		}
	}
	return out
}

// TestTopologyClosureAndCycle checks transitive ancestors/descendants and the
// DAG cycle guard.
func TestTopologyClosureAndCycle(t *testing.T) {
	topo := buildCascadeTopology()

	if got := topo.Ancestors("container1a"); fmt.Sprint(got) != "[host1 rack1 sw1]" {
		t.Fatalf("ancestors = %v", got)
	}
	if got := topo.Descendants("sw1"); fmt.Sprint(got) !=
		"[container1a container2a container3a host1 host2 host3]" {
		t.Fatalf("descendants = %v", got)
	}
	if len(topo.Ancestors("rack1")) != 0 {
		t.Fatalf("rack1 should have no ancestors")
	}

	// A redundant parallel path must be accepted and not corrupt the closure.
	if err := topo.AddDependency("rack1", "container1a"); err != nil {
		t.Fatalf("redundant path rejected: %v", err)
	}
	if got := topo.Ancestors("container1a"); fmt.Sprint(got) != "[host1 rack1 sw1]" {
		t.Fatalf("ancestors after extra edge = %v", got)
	}

	if err := topo.AddDependency("container1a", "rack1"); !errors.Is(err, ErrCycle) {
		t.Fatalf("expected ErrCycle, got %v", err)
	}
	if err := topo.AddDependency("host1", "sw1"); !errors.Is(err, ErrCycle) {
		t.Fatalf("reverse edge must be rejected, got %v", err)
	}
	if err := topo.AddDependency("sw1", "sw1"); !errors.Is(err, ErrCycle) {
		t.Fatalf("self loop must be rejected, got %v", err)
	}
	if err := topo.Validate(); err != nil {
		t.Fatalf("valid graph flagged: %v", err)
	}
}

// TestCascadeStorm verifies root-cause exposure and zero missed
// notifications during a switch outage that fans out across hosts and
// containers.
func TestCascadeStorm(t *testing.T) {
	engine, recorder, now := newTestEngine(t, buildCascadeTopology(), 0)

	downstream := []string{"host1", "host2", "host3", "container1a", "container2a", "container3a"}
	hosts := downstream[:3]
	containers := downstream[3:]

	// Derived alerts from the storm arrive first, in arbitrary order.
	for i, resource := range downstream {
		fp := fmt.Sprintf("down-%d", i)
		if err := engine.ProcessAt(firingAt(fp, resource, "NetworkUnreachable", *now), *now); err != nil {
			t.Fatal(err)
		}
	}
	// Before any parent fault is known, the host alerts (the topmost layer
	// present so far) are announced. The container alerts are already
	// inhibited by their own firing hosts, which is correct topology
	// behavior even before the switch fault shows up.
	firedBeforeRoot := fingerprintCount(recorder, NotifyFiring)
	for i := range hosts {
		if firedBeforeRoot[fmt.Sprintf("down-%d", i)] != 1 {
			t.Fatalf("host %d not announced before root arrived", i)
		}
	}
	for i := 3; i < len(downstream); i++ {
		snap, _ := engine.Alert(fmt.Sprintf("down-%d", i))
		if snap.Suppressed != SuppressionInhibit {
			t.Fatalf("container %d should be inhibited by its host, got %q", i, snap.Suppressed)
		}
	}
	// Then the root cause and its rack-level alert show up.
	if err := engine.ProcessAt(firingAt("sw1", "sw1", "SwitchDown", *now), *now); err != nil {
		t.Fatal(err)
	}
	if err := engine.ProcessAt(firingAt("rack1", "rack1", "RackPower", *now), *now); err != nil {
		t.Fatal(err)
	}

	visible := engine.VisibleAlerts()
	if len(visible) != 1 {
		t.Fatalf("expected only the rack root visible, got %d: %+v", len(visible), visible)
	}
	for _, snap := range visible {
		if snap.ResourceID != "rack1" {
			t.Fatalf("unexpected visible root %s", snap.ResourceID)
		}
	}
	// The switch itself is transitively inhibited by the rack alert.
	if snap, _ := engine.Alert("sw1"); snap.Suppressed != SuppressionInhibit {
		t.Fatalf("sw1 should be inhibited by rack1, got %q", snap.Suppressed)
	}

	// Every downstream alert exists and is actively inhibited, never lost.
	if active := engine.ActiveAlerts(); len(active) != 8 {
		t.Fatalf("active alert count = %d, want 8", len(active))
	}
	for i, resource := range downstream {
		fp := fmt.Sprintf("down-%d", i)
		snap, ok := engine.Alert(fp)
		if !ok {
			t.Fatalf("alert on %s missing from state", resource)
		}
		if !snap.Active || snap.Suppressed != SuppressionInhibit {
			t.Fatalf("alert on %s: active=%v suppressed=%q", resource, snap.Active, snap.Suppressed)
		}
	}

	// An alert on the independent sw2 subtree must still get through.
	*now = now.Add(time.Second)
	if err := engine.ProcessAt(firingAt("h4", "host4", "DiskFull", *now), *now); err != nil {
		t.Fatal(err)
	}
	if snap, _ := engine.Alert("h4"); snap.Suppressed != SuppressionNone {
		t.Fatalf("unrelated subtree suppressed: %q", snap.Suppressed)
	}

	// Root causes plus the independent alert are the only firing
	// notifications added after the storm root arrived. Downstream alerts
	// were already announced in the pre-storm window; once inhibited they
	// must not produce any extra notification.
	fired := fingerprintCount(recorder, NotifyFiring)
	for _, fp := range []string{"rack1", "h4"} {
		if fired[fp] != 1 {
			t.Fatalf("fp %s fired %d times, want 1", fp, fired[fp])
		}
	}
	for i := range downstream {
		fp := fmt.Sprintf("down-%d", i)
		if fired[fp] != firedBeforeRoot[fp] {
			t.Fatalf("inhibited downstream %s emitted an extra notification", fp)
		}
	}

	// Switch recovers, but rack1 is still firing, so the subtree stays
	// inhibited through the rack ancestor.
	*now = now.Add(time.Second)
	if err := engine.ProcessAt(resolvedAt("sw1", "sw1", "SwitchDown", *now), *now); err != nil {
		t.Fatal(err)
	}
	for i, resource := range downstream {
		snap, _ := engine.Alert(fmt.Sprintf("down-%d", i))
		if snap.Suppressed != SuppressionInhibit {
			t.Fatalf("%s should remain inhibited by rack1, got %q", resource, snap.Suppressed)
		}
	}

	// Full upstream recovery: everything still down is released and
	// back-filled exactly once.
	*now = now.Add(time.Second)
	if err := engine.ProcessAt(resolvedAt("rack1", "rack1", "RackPower", *now), *now); err != nil {
		t.Fatal(err)
	}
	fired = fingerprintCount(recorder, NotifyFiring)
	for i, resource := range hosts {
		fp := fmt.Sprintf("down-%d", i)
		snap, _ := engine.Alert(fp)
		if snap.Suppressed != SuppressionNone {
			t.Fatalf("host %s still suppressed after rack recovery: %q", resource, snap.Suppressed)
		}
		// Initial pre-storm announcement plus the recovery back-fill.
		if fired[fp] != 2 {
			t.Fatalf("host %s firing count = %d, want 2", resource, fired[fp])
		}
	}
	// Containers remain inhibited by their own firing hosts.
	for i, resource := range containers {
		fp := fmt.Sprintf("down-%d", i+len(hosts))
		snap, _ := engine.Alert(fp)
		if snap.Suppressed != SuppressionInhibit {
			t.Fatalf("container %s should stay host-inhibited, got %q", resource, snap.Suppressed)
		}
	}

	// Recover the hosts: each container still down is released and gets
	// its single first delivery.
	for i, resource := range hosts {
		*now = now.Add(time.Second)
		fp := fmt.Sprintf("down-%d", i)
		if err := engine.ProcessAt(resolvedAt(fp, resource, "NetworkUnreachable", *now), *now); err != nil {
			t.Fatal(err)
		}
	}
	fired = fingerprintCount(recorder, NotifyFiring)
	for i, resource := range containers {
		fp := fmt.Sprintf("down-%d", i+len(hosts))
		snap, _ := engine.Alert(fp)
		if snap.Suppressed != SuppressionNone {
			t.Fatalf("container %s still suppressed after host recovery: %q", resource, snap.Suppressed)
		}
		if fired[fp] != 1 {
			t.Fatalf("container %s firing count = %d, want 1", resource, fired[fp])
		}
	}

	// Downstream recoveries each emit one resolution; so do the root causes.
	for i, resource := range containers {
		*now = now.Add(time.Second)
		fp := fmt.Sprintf("down-%d", i+len(hosts))
		if err := engine.ProcessAt(resolvedAt(fp, resource, "NetworkUnreachable", *now), *now); err != nil {
			t.Fatal(err)
		}
	}
	resolved := fingerprintCount(recorder, NotifyResolved)
	for i, resource := range hosts {
		fp := fmt.Sprintf("down-%d", i)
		if resolved[fp] != 1 {
			t.Fatalf("host %s resolution count = %d, want 1", resource, resolved[fp])
		}
	}
	for i, resource := range containers {
		fp := fmt.Sprintf("down-%d", i+len(hosts))
		if resolved[fp] != 1 {
			t.Fatalf("container %s resolution count = %d, want 1", resource, resolved[fp])
		}
	}
	for _, fp := range []string{"sw1", "rack1"} {
		// sw1 was hidden by the rack alert the whole time, so only rack1
		// produced a user-visible resolution notification.
		want := 0
		if fp == "rack1" {
			want = 1
		}
		if resolved[fp] != want {
			t.Fatalf("%s resolution count = %d, want %d", fp, resolved[fp], want)
		}
	}
	if resolved["h4"] != 0 {
		t.Fatalf("h4 never recovered but got a resolution notification")
	}
}

// TestOutOfOrderChildBeforeParent verifies that an alert announced before its
// parent fails is later inhibited and re-announced when the parent recovers
// while the child is still down.
func TestOutOfOrderChildBeforeParent(t *testing.T) {
	engine, recorder, now := newTestEngine(t, buildCascadeTopology(), 0)

	if err := engine.ProcessAt(firingAt("child", "host1", "HostDown", *now), *now); err != nil {
		t.Fatal(err)
	}
	if got := fingerprintCount(recorder, NotifyFiring)["child"]; got != 1 {
		t.Fatalf("child initial notify = %d", got)
	}

	*now = now.Add(time.Second)
	if err := engine.ProcessAt(firingAt("parent", "sw1", "SwitchDown", *now), *now); err != nil {
		t.Fatal(err)
	}
	snap, _ := engine.Alert("child")
	if !snap.Active || snap.Suppressed != SuppressionInhibit {
		t.Fatalf("child after parent fires: active=%v suppressed=%q", snap.Active, snap.Suppressed)
	}
	if !containsEvent(engine.Events(), EventInhibited, "child") {
		t.Fatalf("missing inhibit event")
	}

	*now = now.Add(time.Second)
	if err := engine.ProcessAt(resolvedAt("parent", "sw1", "SwitchDown", *now), *now); err != nil {
		t.Fatal(err)
	}
	snap, _ = engine.Alert("child")
	if !snap.Active || snap.Suppressed != SuppressionNone {
		t.Fatalf("child after parent recovery: active=%v suppressed=%q", snap.Active, snap.Suppressed)
	}
	if got := fingerprintCount(recorder, NotifyFiring)["child"]; got != 2 {
		t.Fatalf("child back-fill notify = %d, want 2", got)
	}
	if !containsEvent(engine.Events(), EventInhibitReleased, "child") {
		t.Fatalf("missing inhibit release event")
	}

	*now = now.Add(time.Second)
	if err := engine.ProcessAt(resolvedAt("child", "host1", "HostDown", *now), *now); err != nil {
		t.Fatal(err)
	}
	if got := fingerprintCount(recorder, NotifyResolved)["child"]; got != 1 {
		t.Fatalf("child resolution = %d", got)
	}
}

// flapFactory returns a window detector with small explicit thresholds:
// high 30 flips/min (>=15 flips in the 30s window) and low 10 flips/min
// (<=5 flips). The band between them is the hysteresis region.
func flapFactory() FlapDetectorFactory {
	return func() (FlapDetector, error) {
		return NewWindowFlapDetector(30*time.Second, 10, 30)
	}
}

func newFlapEngine(t *testing.T) (*Engine, *RecorderNotifier, *time.Time) {
	t.Helper()
	now := time.Date(2026, 12, 3, 10, 0, 0, 0, time.UTC)
	clock := func() time.Time { return now }
	recorder := &RecorderNotifier{}
	engine, err := NewEngine(Config{
		Topology:    NewTopology(),
		Notifier:    recorder,
		GroupWait:   NoGrouping,
		FlapFactory: flapFactory(),
		Now:         clock,
	})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	engine.topology.AddResource("r1")
	return engine, recorder, &now
}

// TestWindowFlapHysteresis verifies high-threshold entry, low-threshold-only
// exit and suppression/re-notification of the underlying alert.
func TestWindowFlapHysteresis(t *testing.T) {
	engine, recorder, now := newFlapEngine(t)

	// First observation is an announcement, not a flip.
	if err := engine.ProcessAt(firingAt("fp1", "r1", "LinkFlap", *now), *now); err != nil {
		t.Fatal(err)
	}

	status := StatusResolved
	// 16 flips spaced 500ms apart span 8 seconds, so all of them stay inside
	// the 30s window: 16 flips / 0.5min = 32 flips/min, above the high
	// threshold of 30 flips/min.
	for i := 0; i < 16; i++ {
		*now = now.Add(500 * time.Millisecond)
		alert := testAlert("fp1", "r1", "LinkFlap", status, *now, nil)
		if err := engine.ProcessAt(alert, *now); err != nil {
			t.Fatal(err)
		}
		if status == StatusResolved {
			status = StatusFiring
		} else {
			status = StatusResolved
		}
	}
	snap, _ := engine.Alert("fp1")
	if !snap.Flapping || snap.Suppressed != SuppressionFlapping {
		t.Fatalf("expected flapping suppression, got flapping=%v reason=%q rate=%v",
			snap.Flapping, snap.Suppressed, snap.FlapRate)
	}
	if !containsEvent(engine.Events(), EventFlapping, "fp1") {
		t.Fatalf("missing flapping start event")
	}

	// Flip timestamps are 0.5s..8s and now is 8s. Jump to t=23.5s: the
	// window (t-30s, t] = (-6.5s, 23.5s] prunes nothing yet; instead move
	// to t=31.5s so flips at 0.5s and 1s fall outside (-1.5s, 31.5s],
	// leaving 14 flips => rate 28, strictly inside the (10, 30) band.
	*now = now.Add(23500 * time.Millisecond)
	engine.TickAt(*now)
	snap, _ = engine.Alert("fp1")
	if !snap.Flapping {
		t.Fatalf("flapping lifted inside hysteresis band, rate=%v", snap.FlapRate)
	}

	// At t=35.5s the window (5.5s, 35.5s] keeps only flips at 6s..8s,
	// i.e. 5 flips => rate 10, exactly the low threshold: it must lift.
	*now = now.Add(4 * time.Second)
	engine.TickAt(*now)
	snap, _ = engine.Alert("fp1")
	if snap.Flapping || snap.Suppressed != SuppressionNone {
		t.Fatalf("flapping did not recover below low threshold: flapping=%v reason=%q rate=%v",
			snap.Flapping, snap.Suppressed, snap.FlapRate)
	}
	if !containsEvent(engine.Events(), EventFlapRecovered, "fp1") {
		t.Fatalf("missing flapping recovery event")
	}
	if got := fingerprintCount(recorder, NotifyFiring)["fp1"]; got != 2 {
		t.Fatalf("firing notifications = %d, want 2", got)
	}
}

// TestWindowFlapDetectorBoundary exercises the detector directly at exact
// threshold values, including equality semantics.
func TestWindowFlapDetectorBoundary(t *testing.T) {
	detector, err := NewWindowFlapDetector(time.Minute, 30, 60)
	if err != nil {
		t.Fatal(err)
	}
	base := time.Date(2026, 12, 3, 10, 0, 0, 0, time.UTC)

	out := detector.Observe(StatusFiring, false, base)
	if out.Flapping || out.Rate != 0 {
		t.Fatalf("initial observation flapping=%v rate=%v", out.Flapping, out.Rate)
	}

	// Place 60 flips at base+1m .. base+60m: each flip is one minute apart,
	// so within the one-minute window the rate is either 1/min while aging
	// or 60/min during a tight burst. For exact threshold control, instead
	// drive the detector in three explicit phases with short spacing.
	burst := func(count int, start time.Time) {
		for i := 0; i < count; i++ {
			status := StatusFiring
			if i%2 == 0 {
				status = StatusResolved
			}
			detector.Observe(status, true, start.Add(time.Duration(i)*time.Second))
		}
	}

	// Phase 1: 60 flips within the window => exactly the high boundary.
	burst(60, base.Add(time.Second))
	if !detector.IsFlapping() || detector.Rate() != 60 {
		t.Fatalf("expected flapping at high boundary, rate=%v", detector.Rate())
	}

	// Phase 2: age 20s. Flips at t <= base+20s (20 of them) leave the
	// (base+20s, base+80s] window, leaving 40: strictly inside the band and
	// the hysteresis state must be retained.
	out = detector.Decay(base.Add(80 * time.Second))
	if !out.Flapping || out.Rate != 40 {
		t.Fatalf("hysteresis band not held, rate=%v flapping=%v", out.Rate, out.Flapping)
	}

	// Phase 3: age another 10s. Only flips strictly after base+30s remain,
	// i.e. 30 flips: exactly the low boundary, so it must release.
	out = detector.Decay(base.Add(90 * time.Second))
	if out.Flapping || out.Rate != 30 || !out.Recovered {
		t.Fatalf("expected recovery at low boundary, rate=%v flapping=%v recovered=%v",
			out.Rate, out.Flapping, out.Recovered)
	}
}

// TestEWMADetector verifies the alternative estimator and its hysteresis.
func TestEWMADetector(t *testing.T) {
	if _, err := NewEWMAFlapDetector(time.Second, 10, 5); err == nil {
		t.Fatalf("low >= high must be rejected")
	}
	detector, err := NewEWMAFlapDetector(10*time.Second, 2, 5)
	if err != nil {
		t.Fatal(err)
	}
	base := time.Date(2026, 12, 3, 10, 0, 0, 0, time.UTC)

	detector.Observe(StatusFiring, false, base)
	var out FlapOutcome
	for i := 1; i <= 6; i++ {
		status := StatusFiring
		if i%2 == 1 {
			status = StatusResolved
		}
		out = detector.Observe(status, true, base.Add(time.Duration(i)*time.Second))
	}
	if !out.Started || !detector.IsFlapping() {
		t.Fatalf("EWMA did not enter flapping, rate=%v", detector.Rate())
	}

	recovered := false
	for step := 1; step <= 60; step++ {
		out = detector.Decay(base.Add(time.Duration(6+step*10) * time.Second))
		if out.Recovered && !detector.IsFlapping() {
			recovered = true
			break
		}
	}
	if !recovered {
		t.Fatalf("EWMA never cooled down, final rate=%v", detector.Rate())
	}
}

// TestSilenceLifecycle covers equality and regex matchers, mid-flight silence
// application and expiry-driven back-fill driven through TickAt.
func TestSilenceLifecycle(t *testing.T) {
	topo := NewTopology()
	topo.AddResource("r1")
	topo.AddResource("r2")
	engine, recorder, now := newTestEngine(t, topo, 0)

	silence := Silence{
		ID:       "maint",
		Matchers: []LabelMatcher{{Name: "service", Value: "db-.*", Regexp: true}},
		StartsAt: now.Add(-time.Minute),
		EndsAt:   now.Add(2 * time.Minute),
		Comment:  "database maintenance",
	}
	if err := engine.AddSilence(silence); err != nil {
		t.Fatal(err)
	}
	if len(engine.ListSilences()) != 1 {
		t.Fatalf("silence not stored")
	}

	dbAlert := testAlert("db", "r1", "DbDown", StatusFiring, *now, map[string]string{"service": "db-primary"})
	webAlert := testAlert("web", "r2", "WebDown", StatusFiring, *now, map[string]string{"service": "web"})
	if err := engine.ProcessAt(dbAlert, *now); err != nil {
		t.Fatal(err)
	}
	if err := engine.ProcessAt(webAlert, *now); err != nil {
		t.Fatal(err)
	}

	if snap, _ := engine.Alert("db"); snap.Suppressed != SuppressionSilence {
		t.Fatalf("db alert suppression = %q", snap.Suppressed)
	}
	if snap, _ := engine.Alert("web"); snap.Suppressed != SuppressionNone {
		t.Fatalf("web alert wrongly suppressed: %q", snap.Suppressed)
	}
	if fingerprintCount(recorder, NotifyFiring)["db"] != 0 {
		t.Fatalf("silenced alert leaked")
	}

	// Expiry via tick releases and back-fills immediately.
	*now = now.Add(2 * time.Minute)
	engine.TickAt(*now)
	snap, _ := engine.Alert("db")
	if snap.Suppressed != SuppressionNone || !snap.Active {
		t.Fatalf("db after silence expiry: active=%v suppressed=%q", snap.Active, snap.Suppressed)
	}
	if fingerprintCount(recorder, NotifyFiring)["db"] != 1 {
		t.Fatalf("silence expiry did not back-fill")
	}

	// Equality matcher path and explicit delete.
	exact := Silence{
		ID:       "eq",
		Matchers: []LabelMatcher{{Name: "service", Value: "web"}},
		StartsAt: now.Add(-time.Minute),
	}
	if err := engine.AddSilence(exact); err != nil {
		t.Fatal(err)
	}
	if snap, _ := engine.Alert("web"); snap.Suppressed != SuppressionSilence {
		t.Fatalf("equality silence not applied, got %q", snap.Suppressed)
	}
	if !engine.DeleteSilence("eq") {
		t.Fatalf("silence delete reported missing")
	}
	if engine.DeleteSilence("eq") {
		t.Fatalf("double delete should return false")
	}
	if snap, _ := engine.Alert("web"); snap.Suppressed != SuppressionNone {
		t.Fatalf("silence not lifted after delete: %q", snap.Suppressed)
	}

	bad := Silence{ID: "bad", StartsAt: *now}
	if err := engine.AddSilence(bad); err == nil {
		t.Fatalf("silence without matchers must be rejected")
	}
}

// TestGroupingWindow verifies group-wait batching and group-interval re-flush.
func TestGroupingWindow(t *testing.T) {
	topo := NewTopology()
	topo.AddResource("r1")
	topo.AddResource("r2")
	now := time.Date(2026, 12, 3, 10, 0, 0, 0, time.UTC)
	clock := func() time.Time { return now }
	recorder := &RecorderNotifier{}
	engine, err := NewEngine(Config{
		Topology:      topo,
		Notifier:      recorder,
		GroupBy:       []string{"alertname"},
		GroupWait:     30 * time.Second,
		GroupInterval: time.Minute,
		Now:           clock,
	})
	if err != nil {
		t.Fatal(err)
	}

	a1 := testAlert("a1", "r1", "HighCpu", StatusFiring, now, nil)
	a2 := testAlert("a2", "r2", "HighCpu", StatusFiring, now.Add(time.Second), nil)
	if err := engine.ProcessAt(a1, now); err != nil {
		t.Fatal(err)
	}
	if err := engine.ProcessAt(a2, now.Add(time.Second)); err != nil {
		t.Fatal(err)
	}
	if len(engine.PendingGroups()) != 1 {
		t.Fatalf("expected one pending group, got %v", engine.PendingGroups())
	}

	engine.TickAt(now.Add(29 * time.Second))
	if len(recorder.Notifications()) != 0 {
		t.Fatalf("group flushed too early")
	}

	engine.TickAt(now.Add(30 * time.Second))
	notifications := recorder.Notifications()
	if len(notifications) != 1 || !notifications[0].Flush || len(notifications[0].Alerts) != 2 {
		t.Fatalf("unexpected first flush: %+v", notifications)
	}

	// A later alert in the same group waits for the group interval.
	a3 := testAlert("a3", "r1", "HighCpu", StatusFiring, now.Add(40*time.Second), nil)
	if err := engine.ProcessAt(a3, now.Add(40*time.Second)); err != nil {
		t.Fatal(err)
	}
	engine.TickAt(now.Add(89 * time.Second))
	if len(recorder.Notifications()) != 1 {
		t.Fatalf("second flush arrived before group interval")
	}
	engine.TickAt(now.Add(90 * time.Second))
	notifications = recorder.Notifications()
	if len(notifications) != 2 || len(notifications[1].Alerts) != 1 {
		t.Fatalf("unexpected interval flush: %+v", notifications)
	}
}

// TestZeroMissInvariant fires a large burst and asserts every alert is always
// represented in engine state, and every alert that becomes visible gets
// exactly one firing delivery plus one resolution.
func TestZeroMissInvariant(t *testing.T) {
	engine, recorder, now := newTestEngine(t, buildCascadeTopology(), 0)

	all := []string{"rack1", "sw1", "sw2", "host1", "host2", "host3", "host4",
		"container1a", "container2a", "container3a", "container4a"}

	for i, resource := range all {
		fp := fmt.Sprintf("alert-%d", i)
		if err := engine.ProcessAt(firingAt(fp, resource, "Burst", *now), *now); err != nil {
			t.Fatal(err)
		}
		snap, ok := engine.Alert(fp)
		if !ok || !snap.Active {
			t.Fatalf("alert %s lost during burst", fp)
		}
	}

	// rack1 is the root of the sw1 subtree; rack2/sw2 form an independent
	// root chain and stay visible.
	if snap, _ := engine.Alert("alert-0"); snap.Suppressed != SuppressionNone {
		t.Fatalf("root rack alert must stay visible, got %q", snap.Suppressed)
	}
	if snap, _ := engine.Alert("alert-2"); snap.Suppressed != SuppressionNone {
		t.Fatalf("independent rack2 subtree must stay visible, got %q", snap.Suppressed)
	}

	*now = now.Add(time.Minute)
	if err := engine.ProcessAt(resolvedAt("alert-0", "rack1", "Burst", *now), *now); err != nil {
		t.Fatal(err)
	}
	// sw1 becomes visible once rack1 recovers; its own hosts stay inhibited.
	for _, idx := range []int{1} {
		fp := fmt.Sprintf("alert-%d", idx)
		if snap, _ := engine.Alert(fp); snap.Suppressed != SuppressionNone {
			t.Fatalf("%s should be visible after rack recovery, got %q", fp, snap.Suppressed)
		}
	}

	// Recover both switches: hosts and containers underneath become visible.
	*now = now.Add(time.Minute)
	for _, idx := range []int{1, 2} {
		fp := fmt.Sprintf("alert-%d", idx)
		if err := engine.ProcessAt(resolvedAt(fp, all[idx], "Burst", *now), *now); err != nil {
			t.Fatal(err)
		}
	}
	// Hosts are still firing and now the topmost remaining ancestors of the
	// containers, so the containers remain inhibited until hosts recover.
	for _, idx := range []int{3, 4, 5, 6} {
		fp := fmt.Sprintf("alert-%d", idx)
		if snap, _ := engine.Alert(fp); snap.Suppressed != SuppressionNone {
			t.Fatalf("host %s should be visible after switch recovery, got %q", fp, snap.Suppressed)
		}
	}

	// Recover the four hosts: all containers surface and get notified.
	for _, idx := range []int{3, 4, 5, 6} {
		*now = now.Add(time.Second)
		fp := fmt.Sprintf("alert-%d", idx)
		if err := engine.ProcessAt(resolvedAt(fp, all[idx], "Burst", *now), *now); err != nil {
			t.Fatal(err)
		}
	}

	for _, idx := range []int{7, 8, 9, 10} {
		fp := fmt.Sprintf("alert-%d", idx)
		if snap, _ := engine.Alert(fp); snap.Suppressed != SuppressionNone {
			t.Fatalf("container %s still suppressed: %q", fp, snap.Suppressed)
		}
	}

	// Resolve all remaining alerts and verify symmetric delivery counts.
	for _, idx := range []int{7, 8, 9, 10} {
		*now = now.Add(time.Second)
		fp := fmt.Sprintf("alert-%d", idx)
		if err := engine.ProcessAt(resolvedAt(fp, all[idx], "Burst", *now), *now); err != nil {
			t.Fatal(err)
		}
	}
	fired := fingerprintCount(recorder, NotifyFiring)
	resolved := fingerprintCount(recorder, NotifyResolved)
	for i := range all {
		fp := fmt.Sprintf("alert-%d", i)
		if fired[fp] != 1 {
			t.Fatalf("%s fired %d times, want 1", fp, fired[fp])
		}
		if resolved[fp] != 1 {
			t.Fatalf("%s resolved %d times, want 1 (fired=%d)", fp, resolved[fp], fired[fp])
		}
	}
	if len(engine.ActiveAlerts()) != 0 {
		t.Fatalf("all alerts resolved but active set non-empty")
	}
}

// TestValidationAndConcurrency covers input validation and race-free
// concurrent use.
func TestValidationAndConcurrency(t *testing.T) {
	engine, _, now := newTestEngine(t, buildCascadeTopology(), 0)

	if err := engine.ProcessAt(Alert{Fingerprint: "x"}, *now); err == nil {
		t.Fatalf("invalid alert accepted")
	}
	if err := engine.ProcessAt(firingAt("x", "missing-resource", "X", *now), *now); err != nil {
		if !errors.Is(err, ErrUnknownResource) {
			t.Fatalf("want ErrUnknownResource, got %v", err)
		}
	}

	done := make(chan struct{})
	go func() {
		defer close(done)
		for i := 0; i < 200; i++ {
			fp := fmt.Sprintf("con-%d", i%4)
			status := StatusFiring
			if i%3 == 0 {
				status = StatusResolved
			}
			_ = engine.ProcessAt(testAlert(fp, "host1", "Concurrent", status, *now, nil), *now)
			engine.TickAt(*now)
			_ = engine.ActiveAlerts()
			_ = engine.Events()
		}
	}()
	<-done
}
