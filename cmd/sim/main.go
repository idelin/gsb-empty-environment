// Command sim runs a scripted Alertmanager-style routing and grouping
// simulation against a virtual clock. It exercises continue-fork fan-out,
// regex negative matching, add/resolve flapping, all-resolved draining,
// repeat cadence and mute deferral, then verifies zero-loss coverage and
// throttle invariants. It exits non-zero if any invariant is violated.
package main

import (
	"context"
	"fmt"
	"os"
	"sort"
	"time"

	"prescreen.local/ps-9e13c27f6b/alertgw"
)

type failure struct{ msg string }

func (f *failure) Error() string { return f.msg }

func main() {
	if err := run(); err != nil {
		fmt.Fprintf(os.Stderr, "SIMULATION FAILED: %v\n", err)
		os.Exit(1)
	}
	fmt.Println("SIMULATION OK: zero missed alerts, throttling and mute semantics verified")
}

func run() error {
	base := time.Date(2026, 12, 3, 12, 0, 0, 0, time.UTC)
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()
	tree := buildTree(base)
	d := alertgw.NewDispatcher(tree, clock, rec)

	var routing [][]string
	seed := func(a alertgw.Alert) {
		targets := d.Ingest(a)
		rcvs := make([]string, 0, len(targets))
		for _, tg := range targets {
			rcvs = append(rcvs, tg.Receiver)
		}
		routing = append(routing, rcvs)
	}
	ingest := func(a alertgw.Alert) { d.Ingest(a) }

	events := map[int]func(time.Time){
		0: func(now time.Time) {
			seed(firing("A1", "CPUThrottling", map[string]string{
				"severity": "critical", "service": "api", "instance": "api-1", "team": "sre", "env": "prod",
			}, now))
			seed(firing("A2", "EdgeCPU", map[string]string{
				"severity": "warning", "service": "edge", "env": "dev", "instance": "edge-7", "team": "platform",
			}, now))
			seed(firing("A3", "NightlyBackup", map[string]string{"severity": "info", "job": "backup"}, now))
			seed(firing("A4", "DBConn", map[string]string{
				"severity": "critical", "service": "db", "instance": "db-2", "team": "infra", "env": "prod",
			}, now))
			seed(firing("A5", "NightlyReplication", map[string]string{
				"severity": "critical", "service": "nightly", "team": "sre",
			}, now))
		},
		4: func(now time.Time) {
			ingest(resolved("A2", "EdgeCPU", map[string]string{
				"severity": "warning", "service": "edge", "env": "dev", "instance": "edge-7", "team": "platform",
			}, now))
		},
		6: func(now time.Time) {
			ingest(firing("A2", "EdgeCPU", map[string]string{
				"severity": "warning", "service": "edge", "env": "dev", "instance": "edge-7", "team": "platform",
			}, now))
		},
		8: func(now time.Time) {
			a := firing("A1", "CPUThrottling", map[string]string{
				"severity": "critical", "service": "api", "instance": "api-1", "team": "sre", "env": "prod",
			}, now)
			a.Annotations = alertgw.LabelSet{"summary": "pressure rising"}
			ingest(a)
		},
		30: func(now time.Time) {
			ingest(resolved("A4", "DBConn", map[string]string{
				"severity": "critical", "service": "db", "instance": "db-2", "team": "infra", "env": "prod",
			}, now))
		},
		35: func(now time.Time) {
			ingest(firing("A4", "DBConn", map[string]string{
				"severity": "critical", "service": "db", "instance": "db-2", "team": "infra", "env": "prod",
			}, now))
		},
		40: func(now time.Time) {
			ingest(firing("A3B", "NightlyBackup", map[string]string{
				"severity": "info", "job": "backup", "instance": "bk-2",
			}, now))
		},
		62: func(now time.Time) {
			ingest(resolved("A1", "CPUThrottling", map[string]string{
				"severity": "critical", "service": "api", "instance": "api-1", "team": "sre", "env": "prod",
			}, now))
		},
	}

	ctx := context.Background()
	for offset := 0; offset <= 200; offset++ {
		now := base.Add(time.Duration(offset) * time.Second)
		clock.Set(now)
		if fn, ok := events[offset]; ok {
			fn(now)
		}
		d.Tick(ctx)
	}

	printTimeline(rec.Notifications(), base)

	var errs []string
	check := func(cond bool, msg string) {
		if !cond {
			errs = append(errs, msg)
		}
	}

	wantRouting := [][]string{
		{"api-oncall", "teams", "default"},
		{"edge-dev"},
		{"teams", "nightly"},
		{"db-oncall", "default"},
		{"pager-critical", "teams", "nightly"},
	}
	check(len(routing) == len(wantRouting), fmt.Sprintf("routing seeds=%d want %d", len(routing), len(wantRouting)))
	for i, want := range wantRouting {
		if i < len(routing) && !equalStrings(routing[i], want) {
			errs = append(errs, fmt.Sprintf("seed A%d routing=%v want %v", i+1, routing[i], want))
		}
	}

	check(rec.Count() == 36, fmt.Sprintf("total notifications=%d want 36", rec.Count()))

	expectOffsets := map[string][]int{
		"api-oncall|service=api,instance=api-1": {5, 18, 48, 72},
		"edge-dev|alertname=EdgeCPU":            {10, 130},
		"teams|alertname=CPUThrottling":         {10, 92},
		"default|alertname=CPUThrottling":       {10, 92},
		"teams|alertname=NightlyBackup":         {10, 70, 190},
		"nightly|alertname=NightlyBackup":       {75, 195},
		"db-oncall|service=db":                  {5, 40, 70, 100, 130, 160, 190},
		"default|alertname=DBConn":              {10, 60, 180},
		"pager-critical|service=nightly":        {5, 35, 65, 95, 125, 155, 185},
		"teams|alertname=NightlyReplication":    {10, 130},
		"nightly|alertname=NightlyReplication":  {10, 130},
	}
	byGroup := map[string][]alertgw.Notification{}
	for _, n := range rec.Notifications() {
		byGroup[n.Receiver+"|"+n.GroupKey] = append(byGroup[n.Receiver+"|"+n.GroupKey], n)
	}
	for gid, wantOffsets := range expectOffsets {
		notes := byGroup[gid]
		got := make([]int, 0, len(notes))
		for _, n := range notes {
			got = append(got, int(n.At.Sub(base)/time.Second))
		}
		check(equalInts(got, wantOffsets), fmt.Sprintf("timeline %s offsets=%v want %v", gid, got, wantOffsets))
	}

	// Throttle invariant: consecutive sends in a group are at least its
	// group_interval apart.
	gi := map[string]time.Duration{
		"api-oncall": 10 * time.Second, "db-oncall": 10 * time.Second,
		"pager-critical": 10 * time.Second, "edge-dev": 30 * time.Second,
		"teams": 30 * time.Second, "default": 30 * time.Second, "nightly": 30 * time.Second,
	}
	for gid, notes := range byGroup {
		parts := splitGID(gid)
		interval := gi[parts[0]]
		sort.Slice(notes, func(i, j int) bool { return notes[i].At.Before(notes[j].At) })
		for i := 1; i < len(notes); i++ {
			if gap := notes[i].At.Sub(notes[i-1].At); gap < interval {
				errs = append(errs, fmt.Sprintf("throttle violation %s gap=%v < %v", gid, gap, interval))
			}
		}
	}

	// Zero-loss final-state coverage.
	for _, view := range d.GroupViews() {
		notes := rec.ByGroup(view.ID.Receiver, view.ID.GroupKey)
		check(len(notes) > 0, fmt.Sprintf("group %s never notified", view.ID))
		if len(notes) == 0 {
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
		for fp, status := range view.AlertStates {
			check(delivered[fp] == status, fmt.Sprintf("zero-loss violation %s fp=%s", view.ID, fp))
		}
	}

	// Mute invariants.
	for _, n := range rec.ByGroup("nightly", "alertname=NightlyBackup") {
		check(int(n.At.Sub(base)/time.Second) >= 75, "non-urgent NightlyBackup escaped the mute window")
	}
	nr := rec.ByGroup("nightly", "alertname=NightlyReplication")
	check(len(nr) >= 1 && int(nr[0].At.Sub(base)/time.Second) == 10 && nr[0].Urgent,
		"urgent NightlyReplication must bypass mute at t=10s")

	// Full-recovery notices exactly once per CPU group and groups drain.
	for _, gid := range []string{
		"api-oncall|service=api,instance=api-1",
		"teams|alertname=CPUThrottling",
		"default|alertname=CPUThrottling",
	} {
		notes := byGroup[gid]
		resolved := 0
		for _, n := range notes {
			if n.AllResolved {
				resolved++
			}
		}
		check(resolved == 1, fmt.Sprintf("%s expected 1 all-resolved batch, got %d", gid, resolved))
		check(len(notes) > 0 && notes[len(notes)-1].AllResolved, fmt.Sprintf("%s must end on recovery", gid))
	}

	if len(errs) > 0 {
		return &failure{msg: join(errs)}
	}
	fmt.Printf("groups=%d notifications=%d\n", d.Stats().Groups, rec.Count())
	return nil
}

func buildTree(base time.Time) *alertgw.Route {
	return &alertgw.Route{
		Name: "root", Receiver: "default", GroupBy: []string{"alertname"},
		Timing: alertgw.TimingConfig{GroupWait: 10 * time.Second, GroupInterval: 30 * time.Second, RepeatInterval: 120 * time.Second},
		Children: []*alertgw.Route{
			{
				Name: "critical-fork", Receiver: "pager-critical", Continue: true,
				GroupBy:  []string{"service"},
				Timing:   alertgw.TimingConfig{GroupWait: 5 * time.Second, GroupInterval: 10 * time.Second, RepeatInterval: 30 * time.Second},
				Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("severity", alertgw.OpEqual, "critical")},
				Children: []*alertgw.Route{
					{Name: "crit-db", Receiver: "db-oncall", Continue: false, Matchers: []alertgw.Matcher{
						alertgw.MustNewMatcher("service", alertgw.OpEqual, "db")}},
					{Name: "crit-api", Receiver: "api-oncall", Continue: true, GroupBy: []string{"service", "instance"}, Matchers: []alertgw.Matcher{
						alertgw.MustNewMatcher("service", alertgw.OpEqual, "api")}},
				},
			},
			{
				Name: "edge-dev", Receiver: "edge-dev", Continue: false,
				Matchers: []alertgw.Matcher{
					alertgw.MustNewMatcher("service", alertgw.OpEqual, "edge"),
					alertgw.MustNewMatcher("env", alertgw.OpNotRegexp, "prod|staging"),
				},
			},
			{
				Name: "team-other", Receiver: "teams", Continue: true,
				Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("team", alertgw.OpNotRegexp, "platform|infra")},
			},
			{
				Name: "catchall", Receiver: "default", Continue: false,
				Children: []*alertgw.Route{{
					Name:     "nightly",
					Receiver: "nightly",
					Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("alertname", alertgw.OpRegexp, "Nightly.*")},
					MuteIntervals: []alertgw.MuteInterval{{
						Name:    "maint-window",
						Windows: []alertgw.TimeWindow{{Start: base.Add(5 * time.Second), End: base.Add(75 * time.Second)}},
					}},
				}},
			},
		},
	}
}

func firing(fp, name string, labels map[string]string, at time.Time) alertgw.Alert {
	l := alertgw.LabelSet{"alertname": name}
	for k, v := range labels {
		l[k] = v
	}
	return alertgw.Alert{Fingerprint: fp, Labels: l, Status: alertgw.StatusFiring, StartsAt: at}
}

func resolved(fp, name string, labels map[string]string, at time.Time) alertgw.Alert {
	a := firing(fp, name, labels, at.Add(-time.Second))
	a.Status = alertgw.StatusResolved
	a.EndsAt = at
	return a
}

func printTimeline(notes []alertgw.Notification, base time.Time) {
	fmt.Println("time | receiver        | group                              | reason  | flags            | alerts")
	fmt.Println("-----+----------------+------------------------------------+---------+------------------+------------")
	for _, n := range notes {
		fps := ""
		for _, a := range n.Alerts {
			fps += a.Fingerprint + " "
		}
		flags := fmt.Sprintf("resolved=%-5v urgent=%-5v", n.AllResolved, n.Urgent)
		fmt.Printf("+%3ds | %-15s | %-34s | %-7s | %s | %s\n",
			int(n.At.Sub(base)/time.Second), n.Receiver, n.GroupKey, n.Reason, flags, fps)
	}
	fmt.Println()
}

func equalStrings(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func equalInts(a, b []int) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func splitGID(gid string) []string {
	for i := 0; i < len(gid); i++ {
		if gid[i] == '|' {
			return []string{gid[:i], gid[i+1:]}
		}
	}
	return []string{gid}
}

func join(errs []string) string {
	out := ""
	for _, e := range errs {
		out += "  - " + e + "\n"
	}
	return out
}
