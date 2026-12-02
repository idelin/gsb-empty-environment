package alertgw_test

import (
	"context"
	"fmt"
	"time"

	"prescreen.local/ps-9e13c27f6b/alertgw"
)

// ExampleDispatcher_groupWaitBatch shows two alerts sharing group_by labels
// being coalesced into one initial notification per matched receiver after
// group_wait, with continue=true fanning the alert into two receivers.
func ExampleDispatcher_groupWaitBatch() {
	base := time.Date(2026, 12, 3, 12, 0, 0, 0, time.UTC)
	clock := alertgw.NewVirtualClock(base)
	rec := alertgw.NewRecordingNotifier()

	root := &alertgw.Route{
		Name:     "root",
		Receiver: "default",
		GroupBy:  []string{"alertname"},
		Timing: alertgw.TimingConfig{
			GroupWait:      10 * time.Second,
			GroupInterval:  30 * time.Second,
			RepeatInterval: time.Minute,
		},
		Children: []*alertgw.Route{
			{
				Name:     "cpu-critical",
				Receiver: "cpu-oncall",
				Continue: true,
				Matchers: []alertgw.Matcher{
					alertgw.MustNewMatcher("alertname", alertgw.OpRegexp, "CPU.*"),
					alertgw.MustNewMatcher("severity", alertgw.OpEqual, "critical"),
				},
			},
			{
				Name:     "catch-all",
				Receiver: "default",
			},
		},
	}
	d := alertgw.NewDispatcher(root, clock, rec)

	labels := func(instance string) alertgw.LabelSet {
		return alertgw.LabelSet{"alertname": "CPUThrottling", "severity": "critical", "instance": instance}
	}
	d.Ingest(alertgw.Alert{Fingerprint: "cpu-1", Labels: labels("a-1"), StartsAt: base})
	clock.Advance(5 * time.Second)
	d.Tick(context.Background()) // group_wait has not elapsed yet
	d.Ingest(alertgw.Alert{Fingerprint: "cpu-2", Labels: labels("a-2"), StartsAt: clock.Now()})
	clock.Advance(5 * time.Second) // virtual t = 10s
	d.Tick(context.Background())

	for _, n := range rec.Notifications() {
		fmt.Printf("%s/%s %s at +%ds alerts=%d\n",
			n.Receiver, n.GroupKey, n.Reason,
			int(n.At.Sub(base)/time.Second), len(n.Alerts))
	}
	// Output:
	// cpu-oncall/alertname=CPUThrottling initial at +10s alerts=2
	// default/alertname=CPUThrottling initial at +10s alerts=2
}

func ExampleParseMatcher() {
	m, err := alertgw.ParseMatcher(`env!~"prod|staging"`)
	if err != nil {
		panic(err)
	}
	fmt.Println(m.Name, m.Op, m.Value, m.Match(alertgw.LabelSet{"env": "dev"}))
	// Output: env !~ prod|staging true
}
