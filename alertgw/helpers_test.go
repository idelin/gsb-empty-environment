package alertgw_test

import (
	"context"
	"testing"
	"time"

	"prescreen.local/ps-9e13c27f6b/alertgw"
)

func simBase() time.Time {
	return time.Date(2026, 12, 3, 12, 0, 0, 0, time.UTC)
}

// driveSeconds runs the dispatcher on a one-second virtual clock grid.
// events maps an offset in seconds from base to an action applied before
// that second's Tick.
func driveSeconds(t *testing.T, d *alertgw.Dispatcher, clock *alertgw.VirtualClock, base time.Time, seconds int, events map[int]func(time.Time, *alertgw.Dispatcher)) {
	t.Helper()
	ctx := context.Background()
	for offset := 0; offset <= seconds; offset++ {
		now := base.Add(time.Duration(offset) * time.Second)
		clock.Set(now)
		if fn, ok := events[offset]; ok {
			fn(now, d)
		}
		d.Tick(ctx)
	}
}

func firingAlert(fp, alertName string, extra map[string]string, at time.Time) alertgw.Alert {
	labels := alertgw.LabelSet{"alertname": alertName}
	for k, v := range extra {
		labels[k] = v
	}
	return alertgw.Alert{
		Fingerprint: fp,
		Labels:      labels,
		Status:      alertgw.StatusFiring,
		StartsAt:    at,
	}
}

func resolvedAlert(fp, alertName string, extra map[string]string, at time.Time) alertgw.Alert {
	a := firingAlert(fp, alertName, extra, at.Add(-time.Second))
	a.Status = alertgw.StatusResolved
	a.EndsAt = at
	return a
}

type wantNote struct {
	offset       int
	reason       alertgw.Reason
	fingerprints []string
	allResolved  bool
	urgent       bool
}

func assertTimeline(t *testing.T, rec *alertgw.RecordingNotifier, base time.Time, receiver, groupKey string, want []wantNote) {
	t.Helper()
	notes := rec.ByGroup(receiver, groupKey)
	if len(notes) != len(want) {
		t.Fatalf("group %s/%s: got %d notifications, want %d\n%s",
			receiver, groupKey, len(notes), len(want), formatNotes(notes, base))
	}
	for i, w := range want {
		n := notes[i]
		gotOffset := int(n.At.Sub(base) / time.Second)
		if gotOffset != w.offset {
			t.Errorf("note[%d] at offset %d, want %d (reason=%s)", i, gotOffset, w.offset, n.Reason)
		}
		if n.Reason != w.reason {
			t.Errorf("note[%d] reason=%q, want %q", i, n.Reason, w.reason)
		}
		if n.AllResolved != w.allResolved {
			t.Errorf("note[%d] AllResolved=%v, want %v", i, n.AllResolved, w.allResolved)
		}
		if n.Urgent != w.urgent {
			t.Errorf("note[%d] Urgent=%v, want %v", i, n.Urgent, w.urgent)
		}
		gotFPS := make([]string, 0, len(n.Alerts))
		for _, a := range n.Alerts {
			gotFPS = append(gotFPS, a.Fingerprint)
		}
		if !equalStrings(gotFPS, w.fingerprints) {
			t.Errorf("note[%d] fingerprints=%v, want %v", i, gotFPS, w.fingerprints)
		}
	}
}

func formatNotes(notes []alertgw.Notification, base time.Time) string {
	out := ""
	for _, n := range notes {
		fps := ""
		for _, a := range n.Alerts {
			fps += a.Fingerprint + ","
		}
		out += "  @" + itoa(int(n.At.Sub(base)/time.Second)) + "s " + string(n.Reason) +
			" resolved=" + boolStr(n.AllResolved) + " urgent=" + boolStr(n.Urgent) + " fps=[" + fps + "]\n"
	}
	return out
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

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	neg := n < 0
	if neg {
		n = -n
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	if neg {
		i--
		buf[i] = '-'
	}
	return string(buf[i:])
}

func boolStr(b bool) string {
	if b {
		return "true"
	}
	return "false"
}
