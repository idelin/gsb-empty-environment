package alertgw_test

import (
	"sort"
	"testing"
	"time"

	"prescreen.local/ps-9e13c27f6b/alertgw"
)

// buildSimulationTree constructs the verification topology:
//
//	root (default, group_by=alertname, 10s/30s/120s)
//	├─ critical-fork  severity=critical, continue=true, group_by=service, 5s/10s/30s
//	│  ├─ crit-db     service=db, continue=false          -> db-oncall
//	│  └─ crit-api    service=api, continue=true,
//	│                 group_by=[service,instance]         -> api-oncall
//	├─ edge-dev       service=edge AND env!~prod|staging,
//	│                 continue=false                      -> edge-dev-oncall
//	├─ team-other      team!~platform|infra, continue=true -> teams-other
//	└─ catchall       (no matchers), continue=false
//	   └─ nightly-digest alertname=~Nightly.*, mute [5s,75s) -> nightly-digest
func buildSimulationTree(base time.Time) *alertgw.Route {
	return &alertgw.Route{
		Name:     "root",
		Receiver: "default",
		GroupBy:  []string{"alertname"},
		Timing: alertgw.TimingConfig{
			GroupWait:      10 * time.Second,
			GroupInterval:  30 * time.Second,
			RepeatInterval: 120 * time.Second,
		},
		Children: []*alertgw.Route{
			{
				Name:     "critical-fork",
				Receiver: "pager-critical",
				Continue: true,
				GroupBy:  []string{"service"},
				Timing: alertgw.TimingConfig{
					GroupWait:      5 * time.Second,
					GroupInterval:  10 * time.Second,
					RepeatInterval: 30 * time.Second,
				},
				Matchers: []alertgw.Matcher{
					alertgw.MustNewMatcher("severity", alertgw.OpEqual, "critical"),
				},
				Children: []*alertgw.Route{
					{
						Name:     "crit-db",
						Receiver: "db-oncall",
						Continue: false,
						Matchers: []alertgw.Matcher{
							alertgw.MustNewMatcher("service", alertgw.OpEqual, "db"),
						},
					},
					{
						Name:     "crit-api",
						Receiver: "api-oncall",
						Continue: true,
						GroupBy:  []string{"service", "instance"},
						Matchers: []alertgw.Matcher{
							alertgw.MustNewMatcher("service", alertgw.OpEqual, "api"),
						},
					},
				},
			},
			{
				Name:     "edge-dev",
				Receiver: "edge-dev-oncall",
				Continue: false,
				Matchers: []alertgw.Matcher{
					alertgw.MustNewMatcher("service", alertgw.OpEqual, "edge"),
					alertgw.MustNewMatcher("env", alertgw.OpNotRegexp, "prod|staging"),
				},
			},
			{
				Name:     "team-other",
				Receiver: "teams-other",
				Continue: true,
				Matchers: []alertgw.Matcher{
					alertgw.MustNewMatcher("team", alertgw.OpNotRegexp, "platform|infra"),
				},
			},
			{
				Name:     "catchall",
				Receiver: "default",
				Continue: false,
				Children: []*alertgw.Route{
					{
						Name:     "nightly-digest",
						Receiver: "nightly-digest",
						Matchers: []alertgw.Matcher{
							alertgw.MustNewMatcher("alertname", alertgw.OpRegexp, "Nightly.*"),
						},
						MuteIntervals: []alertgw.MuteInterval{{
							Name: "maint-window",
							Windows: []alertgw.TimeWindow{{
								Start: base.Add(5 * time.Second),
								End:   base.Add(75 * time.Second),
							}},
						}},
					},
				},
			},
		},
	}
}

// TestSimulationComplexContinueFlapClock drives the full topology with a
// one-second virtual clock grid and asserts the exact notification
// timeline of every group plus global zero-loss and throttle invariants.
func TestSimulationComplexContinueFlapClock(t *testing.T) {
	base := simBase()
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	d := alertgw.NewDispatcher(buildSimulationTree(base), clock, rec)

	var routing [][]string
	ingest := func(a alertgw.Alert) {
		d.Ingest(a)
	}
	seed := func(a alertgw.Alert) {
		targets := d.Ingest(a)
		rcvs := make([]string, 0, len(targets))
		for _, tg := range targets {
			rcvs = append(rcvs, tg.Receiver)
		}
		routing = append(routing, rcvs)
	}

	events := map[int]func(time.Time, *alertgw.Dispatcher){
		0: func(now time.Time, _ *alertgw.Dispatcher) {
			// A1: critical API alert that forks into api-oncall,
			// teams-other (negative team regex) and the catch-all default.
			a1 := firingAlert("A1", "CPUThrottling", map[string]string{
				"severity": "critical", "service": "api", "instance": "api-1",
				"team": "sre", "env": "prod",
			}, now)
			seed(a1)

			// A2: edge dev alert matched by the negative-regex branch and
			// stopped there by continue=false.
			seed(firingAlert("A2", "EdgeCPU", map[string]string{
				"severity": "warning", "service": "edge", "env": "dev",
				"instance": "edge-7", "team": "platform",
			}, now))

			// A3: nightly info alert entering the muted digest group and
			// (via missing team + !~) teams-other.
			seed(firingAlert("A3", "NightlyBackup", map[string]string{
				"severity": "info", "job": "backup",
			}, now))

			// A4: critical DB alert -> db-oncall (first matching child
			// stops the fork) plus catch-all default.
			seed(firingAlert("A4", "DBConn", map[string]string{
				"severity": "critical", "service": "db", "instance": "db-2",
				"team": "infra", "env": "prod",
			}, now))

			// A5: critical nightly alert; the fork has no matching child so
			// critical-fork itself targets pager-critical; it also reaches
			// teams-other and the muted nightly group (urgent bypass).
			seed(firingAlert("A5", "NightlyReplication", map[string]string{
				"severity": "critical", "service": "nightly", "team": "sre",
			}, now))
		},
		4: func(now time.Time, _ *alertgw.Dispatcher) {
			ingest(resolvedAlert("A2", "EdgeCPU", map[string]string{
				"severity": "warning", "service": "edge", "env": "dev",
				"instance": "edge-7", "team": "platform",
			}, now))
		},
		6: func(now time.Time, _ *alertgw.Dispatcher) {
			ingest(firingAlert("A2", "EdgeCPU", map[string]string{
				"severity": "warning", "service": "edge", "env": "dev",
				"instance": "edge-7", "team": "platform",
			}, now))
		},
		8: func(now time.Time, _ *alertgw.Dispatcher) {
			a1 := firingAlert("A1", "CPUThrottling", map[string]string{
				"severity": "critical", "service": "api", "instance": "api-1",
				"team": "sre", "env": "prod",
			}, now)
			a1.Annotations = alertgw.LabelSet{"summary": "throttle pressure rising"}
			ingest(a1)
		},
		30: func(now time.Time, _ *alertgw.Dispatcher) {
			ingest(resolvedAlert("A4", "DBConn", map[string]string{
				"severity": "critical", "service": "db", "instance": "db-2",
				"team": "infra", "env": "prod",
			}, now))
		},
		35: func(now time.Time, _ *alertgw.Dispatcher) {
			ingest(firingAlert("A4", "DBConn", map[string]string{
				"severity": "critical", "service": "db", "instance": "db-2",
				"team": "infra", "env": "prod",
			}, now))
		},
		40: func(now time.Time, _ *alertgw.Dispatcher) {
			// Same alertname as A3 -> same NightlyBackup group key, new
			// fingerprint batches into the muted group.
			ingest(firingAlert("A3B", "NightlyBackup", map[string]string{
				"severity": "info", "job": "backup", "instance": "bk-2",
			}, now))
		},
		62: func(now time.Time, _ *alertgw.Dispatcher) {
			ingest(resolvedAlert("A1", "CPUThrottling", map[string]string{
				"severity": "critical", "service": "api", "instance": "api-1",
				"team": "sre", "env": "prod",
			}, now))
		},
	}

	driveSeconds(t, d, clock, base, 200, events)

	// 1) Routing topology: exact receiver fan-out for every seed alert.
	wantRouting := [][]string{
		{"api-oncall", "teams-other", "default"},
		{"edge-dev-oncall"},
		{"teams-other", "nightly-digest"},
		{"db-oncall", "default"},
		{"pager-critical", "teams-other", "nightly-digest"},
	}
	if len(routing) != len(wantRouting) {
		t.Fatalf("routing captures %d seed alerts, want %d", len(routing), len(wantRouting))
	}
	for i, want := range wantRouting {
		if !equalStrings(routing[i], want) {
			t.Errorf("seed A%d routing = %v, want %v", i+1, routing[i], want)
		}
	}

	// 2) Exact per-group timelines (offset seconds from base).
	assertTimeline(t, rec, base, "api-oncall", "service=api,instance=api-1", []wantNote{
		{offset: 5, reason: alertgw.ReasonInitial, fingerprints: []string{"A1"}, urgent: true},
		{offset: 18, reason: alertgw.ReasonUpdate, fingerprints: []string{"A1"}, urgent: true},
		{offset: 48, reason: alertgw.ReasonRepeat, fingerprints: []string{"A1"}, urgent: true},
		{offset: 72, reason: alertgw.ReasonUpdate, fingerprints: []string{"A1"}, allResolved: true, urgent: true},
	})
	assertTimeline(t, rec, base, "edge-dev-oncall", "alertname=EdgeCPU", []wantNote{
		{offset: 10, reason: alertgw.ReasonInitial, fingerprints: []string{"A2"}},
		{offset: 130, reason: alertgw.ReasonRepeat, fingerprints: []string{"A2"}},
	})
	assertTimeline(t, rec, base, "teams-other", "alertname=CPUThrottling", []wantNote{
		{offset: 10, reason: alertgw.ReasonInitial, fingerprints: []string{"A1"}, urgent: true},
		{offset: 92, reason: alertgw.ReasonUpdate, fingerprints: []string{"A1"}, allResolved: true, urgent: true},
	})
	assertTimeline(t, rec, base, "default", "alertname=CPUThrottling", []wantNote{
		{offset: 10, reason: alertgw.ReasonInitial, fingerprints: []string{"A1"}, urgent: true},
		{offset: 92, reason: alertgw.ReasonUpdate, fingerprints: []string{"A1"}, allResolved: true, urgent: true},
	})
	assertTimeline(t, rec, base, "teams-other", "alertname=NightlyBackup", []wantNote{
		{offset: 10, reason: alertgw.ReasonInitial, fingerprints: []string{"A3"}},
		{offset: 70, reason: alertgw.ReasonUpdate, fingerprints: []string{"A3", "A3B"}},
		{offset: 190, reason: alertgw.ReasonRepeat, fingerprints: []string{"A3", "A3B"}},
	})
	assertTimeline(t, rec, base, "nightly-digest", "alertname=NightlyBackup", []wantNote{
		{offset: 75, reason: alertgw.ReasonInitial, fingerprints: []string{"A3", "A3B"}},
		{offset: 195, reason: alertgw.ReasonRepeat, fingerprints: []string{"A3", "A3B"}},
	})
	assertTimeline(t, rec, base, "db-oncall", "service=db", []wantNote{
		{offset: 5, reason: alertgw.ReasonInitial, fingerprints: []string{"A4"}, urgent: true},
		{offset: 40, reason: alertgw.ReasonUpdate, fingerprints: []string{"A4"}, urgent: true},
		{offset: 70, reason: alertgw.ReasonRepeat, fingerprints: []string{"A4"}, urgent: true},
		{offset: 100, reason: alertgw.ReasonRepeat, fingerprints: []string{"A4"}, urgent: true},
		{offset: 130, reason: alertgw.ReasonRepeat, fingerprints: []string{"A4"}, urgent: true},
		{offset: 160, reason: alertgw.ReasonRepeat, fingerprints: []string{"A4"}, urgent: true},
		{offset: 190, reason: alertgw.ReasonRepeat, fingerprints: []string{"A4"}, urgent: true},
	})
	assertTimeline(t, rec, base, "default", "alertname=DBConn", []wantNote{
		{offset: 10, reason: alertgw.ReasonInitial, fingerprints: []string{"A4"}, urgent: true},
		{offset: 60, reason: alertgw.ReasonUpdate, fingerprints: []string{"A4"}, urgent: true},
		{offset: 180, reason: alertgw.ReasonRepeat, fingerprints: []string{"A4"}, urgent: true},
	})
	assertTimeline(t, rec, base, "pager-critical", "service=nightly", []wantNote{
		{offset: 5, reason: alertgw.ReasonInitial, fingerprints: []string{"A5"}, urgent: true},
		{offset: 35, reason: alertgw.ReasonRepeat, fingerprints: []string{"A5"}, urgent: true},
		{offset: 65, reason: alertgw.ReasonRepeat, fingerprints: []string{"A5"}, urgent: true},
		{offset: 95, reason: alertgw.ReasonRepeat, fingerprints: []string{"A5"}, urgent: true},
		{offset: 125, reason: alertgw.ReasonRepeat, fingerprints: []string{"A5"}, urgent: true},
		{offset: 155, reason: alertgw.ReasonRepeat, fingerprints: []string{"A5"}, urgent: true},
		{offset: 185, reason: alertgw.ReasonRepeat, fingerprints: []string{"A5"}, urgent: true},
	})
	assertTimeline(t, rec, base, "teams-other", "alertname=NightlyReplication", []wantNote{
		{offset: 10, reason: alertgw.ReasonInitial, fingerprints: []string{"A5"}, urgent: true},
		{offset: 130, reason: alertgw.ReasonRepeat, fingerprints: []string{"A5"}, urgent: true},
	})
	assertTimeline(t, rec, base, "nightly-digest", "alertname=NightlyReplication", []wantNote{
		{offset: 10, reason: alertgw.ReasonInitial, fingerprints: []string{"A5"}, urgent: true},
		{offset: 130, reason: alertgw.ReasonRepeat, fingerprints: []string{"A5"}, urgent: true},
	})

	// 3) Global count matches the sum of golden timelines (36).
	if got := rec.Count(); got != 36 {
		t.Fatalf("total notifications = %d, want 36\n%s", got, dumpTimeline(rec.Notifications(), base))
	}

	assertSimulationInvariants(t, d, rec, base)

	t.Logf("simulation delivered %d notifications across %d groups", rec.Count(), d.Stats().Groups)
	for _, n := range rec.Notifications() {
		t.Logf("  t=%3ds %-16s %-28s %-7s resolved=%-5v urgent=%-5v alerts=%v",
			int(n.At.Sub(base)/time.Second), n.Receiver, n.GroupKey, n.Reason,
			n.AllResolved, n.Urgent, fingerprintsOf(n.Alerts))
	}
}

// assertSimulationInvariants checks zero-loss coverage and precise throttle
// properties that hold independently of the golden timelines.
func assertSimulationInvariants(t *testing.T, d *alertgw.Dispatcher, rec *alertgw.RecordingNotifier, base time.Time) {
	t.Helper()

	groupInterval := map[string]time.Duration{
		"api-oncall":      10 * time.Second,
		"db-oncall":       10 * time.Second,
		"pager-critical":  10 * time.Second,
		"edge-dev-oncall": 30 * time.Second,
		"teams-other":     30 * time.Second,
		"default":         30 * time.Second,
		"nightly-digest":  30 * time.Second,
	}

	// Throttle: every pair of consecutive sends in a group is at least one
	// group_interval apart after the initial flush.
	byGroup := map[alertgw.GroupID][]alertgw.Notification{}
	for _, n := range rec.Notifications() {
		byGroup[n.GroupID] = append(byGroup[n.GroupID], n)
	}
	for gid, notes := range byGroup {
		sort.Slice(notes, func(i, j int) bool { return notes[i].At.Before(notes[j].At) })
		gi := groupInterval[gid.Receiver]
		for i := 1; i < len(notes); i++ {
			gap := notes[i].At.Sub(notes[i-1].At)
			if gap < gi {
				t.Errorf("throttle violation %s: gap %v < group_interval %v between t=%ds and t=%ds",
					gid, gap, gi,
					int(notes[i-1].At.Sub(base)/time.Second), int(notes[i].At.Sub(base)/time.Second))
			}
		}
	}

	// Zero loss of final state: the last notification of every group must
	// contain the latest status of every alert currently in the group.
	for _, view := range d.GroupViews() {
		notes := rec.ByGroup(view.ID.Receiver, view.ID.GroupKey)
		if len(notes) == 0 {
			t.Errorf("group %s never delivered a notification", view.ID)
			continue
		}
		last := notes[len(notes)-1]
		delivered := map[string]alertgw.Status{}
		for _, a := range last.Alerts {
			if a.IsResolved() {
				delivered[a.Fingerprint] = alertgw.StatusResolved
			} else {
				delivered[a.Fingerprint] = alertgw.StatusFiring
			}
		}
		for fp, wantStatus := range view.AlertStates {
			if got, ok := delivered[fp]; !ok || got != wantStatus {
				t.Errorf("zero-loss violation group %s fp %s: last notification status=%q ok=%v, group state=%q",
					view.ID, fp, got, ok, wantStatus)
			}
		}
	}

	// Resolved correctness: A1's full recovery is announced to all three
	// groups that carried it, each exactly once as an all-resolved batch,
	// and those groups then drain (no repeat storm).
	for _, gid := range []alertgw.GroupID{
		{Receiver: "api-oncall", GroupKey: "service=api,instance=api-1"},
		{Receiver: "teams-other", GroupKey: "alertname=CPUThrottling"},
		{Receiver: "default", GroupKey: "alertname=CPUThrottling"},
	} {
		notes := rec.ByGroup(gid.Receiver, gid.GroupKey)
		var resolvedBatches int
		for _, n := range notes {
			if n.AllResolved {
				resolvedBatches++
				if len(n.Alerts) != 1 || n.Alerts[0].Fingerprint != "A1" {
					t.Errorf("resolved batch for %s should contain only A1, got %v", gid, fingerprintsOf(n.Alerts))
				}
			}
		}
		if resolvedBatches != 1 {
			t.Errorf("group %s expected exactly 1 all-resolved batch, got %d", gid, resolvedBatches)
		}
		if last := notes[len(notes)-1]; !last.AllResolved {
			t.Errorf("group %s should end on the recovery batch", gid)
		}
	}

	// Mute correctness: no non-urgent nightly batch escapes the window
	// [5s,75s); the urgent NightlyReplication batch does bypass at 10s and
	// the deferred NightlyBackup batch lands exactly at 75s.
	for _, n := range rec.ByGroup("nightly-digest", "alertname=NightlyBackup") {
		off := int(n.At.Sub(base) / time.Second)
		if off < 75 {
			t.Errorf("non-urgent NightlyBackup notification escaped mute at t=%ds", off)
		}
	}
	nr := rec.ByGroup("nightly-digest", "alertname=NightlyReplication")
	if len(nr) < 1 || int(nr[0].At.Sub(base)/time.Second) != 10 || !nr[0].Urgent {
		t.Errorf("urgent NightlyReplication should bypass mute at t=10s, got %+v", nr)
	}
}

func fingerprintsOf(alerts []alertgw.Alert) []string {
	out := make([]string, 0, len(alerts))
	for _, a := range alerts {
		out = append(out, a.Fingerprint)
	}
	return out
}

func dumpTimeline(notes []alertgw.Notification, base time.Time) string {
	out := ""
	for _, n := range notes {
		out += formatNotes([]alertgw.Notification{n}, base)
	}
	return out
}
