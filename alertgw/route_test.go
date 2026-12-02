package alertgw_test

import (
	"reflect"
	"testing"
	"time"

	"prescreen.local/ps-9e13c27f6b/alertgw"
)

func receivers(routes []*alertgw.Route) []string {
	out := make([]string, 0, len(routes))
	for _, r := range routes {
		out = append(out, r.Receiver)
	}
	return out
}

func TestRouteFirstMatchStops(t *testing.T) {
	first := &alertgw.Route{
		Name: "first", Receiver: "r-first",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("team", alertgw.OpEqual, "a")},
		Continue: false,
	}
	second := &alertgw.Route{
		Name: "second", Receiver: "r-second",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("team", alertgw.OpEqual, "a")},
		Continue: false,
	}
	root := &alertgw.Route{Name: "root", Receiver: "root", Children: []*alertgw.Route{first, second}}
	root.BindParents()

	got := receivers(root.Match(alertgw.LabelSet{"team": "a"}))
	if want := []string{"r-first"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("continue=false: got %v, want %v", got, want)
	}

	// Non-matching first sibling is skipped; the second matches.
	other := &alertgw.Route{
		Name: "other", Receiver: "r-other",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("team", alertgw.OpEqual, "b")},
		Continue: false,
	}
	tree := &alertgw.Route{Name: "root", Children: []*alertgw.Route{other, second}}
	tree.BindParents()
	if got := receivers(tree.Match(alertgw.LabelSet{"team": "a"})); !reflect.DeepEqual(got, []string{"r-second"}) {
		t.Fatalf("non-matching sibling should be skipped, got %v", got)
	}
}

func TestRouteContinueForkFansOut(t *testing.T) {
	branch1 := &alertgw.Route{
		Name: "fork-1", Receiver: "g1",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("severity", alertgw.OpEqual, "critical")},
		Continue: true,
	}
	branch2 := &alertgw.Route{
		Name: "fork-2", Receiver: "g2",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("team", alertgw.OpNotRegexp, "platform|infra")},
		Continue: true,
	}
	catchAll := &alertgw.Route{Name: "catch", Receiver: "g3", Continue: false}
	root := &alertgw.Route{Name: "root", Children: []*alertgw.Route{branch1, branch2, catchAll}}
	root.BindParents()

	got := receivers(root.Match(alertgw.LabelSet{"severity": "critical", "team": "sre"}))
	want := []string{"g1", "g2", "g3"}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("continue=true fork: got %v, want %v", got, want)
	}

	// The first branch with Continue=false stops penetration even if later
	// siblings would also match.
	stopper := &alertgw.Route{
		Name: "stopper", Receiver: "stop",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("env", alertgw.OpEqual, "prod")},
		Continue: false,
	}
	later := &alertgw.Route{
		Name: "later", Receiver: "later",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("env", alertgw.OpEqual, "prod")},
	}
	tree := &alertgw.Route{Name: "root", Children: []*alertgw.Route{stopper, later}}
	tree.BindParents()
	if got := receivers(tree.Match(alertgw.LabelSet{"env": "prod"})); !reflect.DeepEqual(got, []string{"stop"}) {
		t.Fatalf("stop branch must prevent later siblings, got %v", got)
	}
}

func TestRouteDescendantWinsAndParentNotTarget(t *testing.T) {
	child := &alertgw.Route{
		Name: "leaf", Receiver: "leaf-receiver",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("service", alertgw.OpEqual, "db")},
	}
	parent := &alertgw.Route{
		Name: "parent", Receiver: "parent-receiver",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("severity", alertgw.OpEqual, "critical")},
		Continue: true,
		Children: []*alertgw.Route{child},
	}
	root := &alertgw.Route{Name: "root", Receiver: "root-receiver", Children: []*alertgw.Route{parent}}
	root.BindParents()

	// Alert matching parent and child -> only the leaf is a target.
	got := receivers(root.Match(alertgw.LabelSet{"severity": "critical", "service": "db"}))
	if !reflect.DeepEqual(got, []string{"leaf-receiver"}) {
		t.Fatalf("descendant match should shadow parent, got %v", got)
	}

	// Alert matching parent but no child -> parent itself is the target.
	got = receivers(root.Match(alertgw.LabelSet{"severity": "critical", "service": "api"}))
	if !reflect.DeepEqual(got, []string{"parent-receiver"}) {
		t.Fatalf("parent should be target when no child matches, got %v", got)
	}

	// An alert that matches the match-all root but no child branch falls
	// back to the root route itself (the default receiver).
	if got := receivers(root.Match(alertgw.LabelSet{"severity": "warning"})); !reflect.DeepEqual(got, []string{"root-receiver"}) {
		t.Fatalf("match-all root should be the fallback target, got %v", got)
	}

	// A root with its own matcher that the alert fails yields no targets.
	scopedRoot := &alertgw.Route{
		Name: "scoped", Receiver: "scoped-r",
		Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("env", alertgw.OpEqual, "prod")},
		Children: []*alertgw.Route{child},
	}
	scopedRoot.BindParents()
	if got := scopedRoot.Match(alertgw.LabelSet{"env": "dev", "service": "db"}); len(got) != 0 {
		t.Fatalf("root matcher failure should yield no targets, got %v", receivers(got))
	}
}

func TestRouteNegativeRegexRouting(t *testing.T) {
	devOnly := &alertgw.Route{
		Name: "edge-dev", Receiver: "edge-dev",
		Matchers: []alertgw.Matcher{
			alertgw.MustNewMatcher("service", alertgw.OpEqual, "edge"),
			alertgw.MustNewMatcher("env", alertgw.OpNotRegexp, "prod|staging"),
		},
		Continue: false,
	}
	prodOnly := &alertgw.Route{
		Name: "edge-prod", Receiver: "edge-prod",
		Matchers: []alertgw.Matcher{
			alertgw.MustNewMatcher("service", alertgw.OpEqual, "edge"),
			alertgw.MustNewMatcher("env", alertgw.OpRegexp, "prod|staging"),
		},
	}
	root := &alertgw.Route{Name: "root", Children: []*alertgw.Route{devOnly, prodOnly}}
	root.BindParents()

	if got := receivers(root.Match(alertgw.LabelSet{"service": "edge", "env": "dev"})); !reflect.DeepEqual(got, []string{"edge-dev"}) {
		t.Fatalf("dev alert should hit negative-regex route only, got %v", got)
	}
	if got := receivers(root.Match(alertgw.LabelSet{"service": "edge", "env": "prod"})); !reflect.DeepEqual(got, []string{"edge-prod"}) {
		t.Fatalf("prod alert should hit positive-regex route, got %v", got)
	}
}

func TestEffectiveInheritance(t *testing.T) {
	root := &alertgw.Route{
		Name: "root", Receiver: "default",
		GroupBy: []string{"alertname"},
		Timing: alertgw.TimingConfig{
			GroupWait:      10 * time.Second,
			GroupInterval:  30 * time.Second,
			RepeatInterval: 120 * time.Second,
		},
		Children: []*alertgw.Route{
			{
				Name: "child-inherit", Receiver: "child",
				Matchers: []alertgw.Matcher{alertgw.MustNewMatcher("x", alertgw.OpEqual, "y")},
			},
			{
				Name: "child-override", Receiver: "child-over",
				GroupBy: []string{"service", "instance"},
				Timing:  alertgw.TimingConfig{GroupWait: 5 * time.Second},
			},
		},
	}
	root.BindParents()

	inherit := root.Children[0].Effective()
	if inherit.GroupWait != 10*time.Second || inherit.GroupInterval != 30*time.Second ||
		inherit.RepeatInterval != 120*time.Second {
		t.Fatalf("timing not inherited: %+v", inherit)
	}
	if !reflect.DeepEqual(inherit.GroupBy, []string{"alertname"}) {
		t.Fatalf("group_by not inherited: %v", inherit.GroupBy)
	}
	if inherit.Path != "/root/child-inherit" {
		t.Fatalf("unexpected path %q", inherit.Path)
	}

	over := root.Children[1].Effective()
	if over.GroupWait != 5*time.Second {
		t.Fatalf("explicit group_wait should win, got %v", over.GroupWait)
	}
	if over.GroupInterval != 30*time.Second || over.RepeatInterval != 120*time.Second {
		t.Fatalf("unset timing fields should still inherit: %+v", over)
	}
	if !reflect.DeepEqual(over.GroupBy, []string{"service", "instance"}) {
		t.Fatalf("override group_by wrong: %v", over.GroupBy)
	}

	// A standalone route with no ancestors falls back to package defaults.
	solo := &alertgw.Route{Name: "solo", Receiver: "solo-r"}
	eff := solo.Effective()
	if eff.GroupWait != alertgw.DefaultGroupWait || eff.GroupInterval != alertgw.DefaultGroupInterval ||
		eff.RepeatInterval != alertgw.DefaultRepeatInterval {
		t.Fatalf("package defaults not applied: %+v", eff)
	}
	if !reflect.DeepEqual(eff.GroupBy, alertgw.DefaultGroupBy) {
		t.Fatalf("default group_by wrong: %v", eff.GroupBy)
	}
}

func TestGroupKey(t *testing.T) {
	labels := alertgw.LabelSet{"alertname": "CPU", "service": "api", "instance": "a-1"}
	if got := alertgw.GroupKey([]string{"service", "instance"}, labels); got != "service=api,instance=a-1" {
		t.Fatalf("group key mismatch: %q", got)
	}
	if got := alertgw.GroupKey(nil, labels); got != "" {
		t.Fatalf("nil group_by yields the constant key at GroupKey level, got %q", got)
	}
	if got := alertgw.GroupKey([]string{}, labels); got != "" {
		t.Fatalf("empty group_by should yield constant key, got %q", got)
	}
	if got := alertgw.GroupKey([]string{"missing"}, labels); got != "missing=" {
		t.Fatalf("missing group_by label should render empty value, got %q", got)
	}
}

func TestAddChildBindsParent(t *testing.T) {
	root := &alertgw.Route{Name: "root"}
	child := &alertgw.Route{Name: "child"}
	root.AddChild(child)
	eff := child.Effective()
	if eff.Path != "/root/child" {
		t.Fatalf("AddChild should bind parent, path=%q", eff.Path)
	}
}
