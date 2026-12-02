package alertgw_test

import (
	"testing"

	"prescreen.local/ps-9e13c27f6b/alertgw"
)

func TestParseMatcher(t *testing.T) {
	cases := []struct {
		expr  string
		name  string
		op    alertgw.Op
		value string
	}{
		{`severity=critical`, "severity", alertgw.OpEqual, "critical"},
		{`env!="prod"`, "env", alertgw.OpNotEqual, "prod"},
		{`alertname=~"^CPU.*$"`, "alertname", alertgw.OpRegexp, "^CPU.*$"},
		{`env!~prod|staging`, "env", alertgw.OpNotRegexp, "prod|staging"},
		{` team = api `, "team", alertgw.OpEqual, "api"},
		{`query="a!=b"`, "query", alertgw.OpEqual, "a!=b"},
		{`name=~"cpu-.*"`, "name", alertgw.OpRegexp, "cpu-.*"},
	}
	for _, tc := range cases {
		m, err := alertgw.ParseMatcher(tc.expr)
		if err != nil {
			t.Fatalf("ParseMatcher(%q) unexpected error: %v", tc.expr, err)
		}
		if m.Name != tc.name || m.Op != tc.op || m.Value != tc.value {
			t.Fatalf("ParseMatcher(%q) = %+v, want name=%q op=%q value=%q", tc.expr, m, tc.name, tc.op, tc.value)
		}
	}

	for _, bad := range []string{"", "no-operator", "=value", `name=~"[unclosed"`} {
		if _, err := alertgw.ParseMatcher(bad); err == nil {
			t.Fatalf("ParseMatcher(%q) expected error", bad)
		}
	}
}

func TestMatcherMatchSemantics(t *testing.T) {
	labels := alertgw.LabelSet{
		"alertname": "CPUThrottling",
		"severity":  "critical",
		"env":       "prod",
		"team":      "sre",
	}

	eq := alertgw.MustNewMatcher("severity", alertgw.OpEqual, "critical")
	if !eq.Match(labels) {
		t.Fatal("expected severity=critical to match")
	}
	if alertgw.MustNewMatcher("severity", alertgw.OpEqual, "warning").Match(labels) {
		t.Fatal("severity=warning must not match")
	}

	// != treats a missing label as the empty string.
	if !alertgw.MustNewMatcher("team", alertgw.OpNotEqual, "platform").Match(labels) {
		t.Fatal("team!=platform must match team=sre")
	}
	if alertgw.MustNewMatcher("missing", alertgw.OpNotEqual, "").Match(labels) {
		t.Fatal("missing!=\"\" must not match a missing label (both are empty)")
	}
	if !alertgw.MustNewMatcher("missing", alertgw.OpNotEqual, "x").Match(labels) {
		t.Fatal("missing!=x must match when the label is absent")
	}

	// Regexes are fully anchored: "cpu" does not match "CPUThrottling"
	// (case-sensitive), while "CPU.*" does.
	if alertgw.MustNewMatcher("alertname", alertgw.OpRegexp, "CPU").Match(labels) {
		t.Fatal(`anchored =~/CPU/ must not match "CPUThrottling"`)
	}
	if !alertgw.MustNewMatcher("alertname", alertgw.OpRegexp, "CPU.*").Match(labels) {
		t.Fatal(`=~/CPU.*/ must match "CPUThrottling"`)
	}
	if !alertgw.MustNewMatcher("env", alertgw.OpRegexp, "prod|staging").Match(labels) {
		t.Fatal("alternation regex must match prod")
	}

	// Negative regex is the error-prone case: it must be true exactly when
	// the anchored regex does not match, including missing labels.
	neg := alertgw.MustNewMatcher("env", alertgw.OpNotRegexp, "prod|staging")
	if neg.Match(labels) {
		t.Fatal("env!~prod|staging must be false for env=prod")
	}
	devLabels := alertgw.LabelSet{"env": "dev"}
	if !neg.Match(devLabels) {
		t.Fatal("env!~prod|staging must be true for env=dev")
	}
	if !alertgw.MustNewMatcher("team", alertgw.OpNotRegexp, "platform|infra").Match(
		alertgw.LabelSet{"team": "devops"}) {
		t.Fatal("team!~platform|infra must match team=devops")
	}
	if alertgw.MustNewMatcher("team", alertgw.OpNotRegexp, "platform|infra").Match(
		alertgw.LabelSet{"team": "infra"}) {
		t.Fatal("team!~platform|infra must be false for team=infra")
	}
	// Missing label against a pattern that cannot match "" -> !~ matches.
	if !alertgw.MustNewMatcher("team", alertgw.OpNotRegexp, "platform|infra").Match(
		alertgw.LabelSet{}) {
		t.Fatal("!~ must match a missing label when the pattern cannot match empty")
	}
	// A pattern that matches empty makes !~ false even for missing labels.
	if alertgw.MustNewMatcher("team", alertgw.OpNotRegexp, ".*").Match(alertgw.LabelSet{}) {
		t.Fatal("team!~.* must be false because .* matches the empty value")
	}

	if _, err := alertgw.NewMatcher("x", alertgw.OpRegexp, "([unclosed"); err == nil {
		t.Fatal("invalid regex must fail construction")
	}
	if _, err := alertgw.NewMatcher("x", alertgw.Op("??"), "v"); err == nil {
		t.Fatal("unknown operator must fail")
	}
}

func TestMatchAll(t *testing.T) {
	ms := []alertgw.Matcher{
		alertgw.MustNewMatcher("service", alertgw.OpEqual, "edge"),
		alertgw.MustNewMatcher("env", alertgw.OpNotRegexp, "prod"),
	}
	if !alertgw.MatchAll(ms, alertgw.LabelSet{"service": "edge", "env": "dev"}) {
		t.Fatal("expected all matchers to match")
	}
	if alertgw.MatchAll(ms, alertgw.LabelSet{"service": "edge", "env": "prod"}) {
		t.Fatal("expected MatchAll to fail when one matcher fails")
	}
	if !alertgw.MatchAll(nil, alertgw.LabelSet{"anything": "goes"}) {
		t.Fatal("empty matcher list must match all labels")
	}
}
