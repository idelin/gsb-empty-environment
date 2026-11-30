package mqtt5sec

import (
	"errors"
	"testing"
)

func TestMatchTopicWildcards(t *testing.T) {
	cases := []struct {
		filter string
		topic  string
		want   bool
	}{
		// Basic literal / single-level / multi-level.
		{"a/b/c", "a/b/c", true},
		{"a/b/c", "a/x/c", false},
		{"a/+/c", "a/b/c", true},
		{"a/+/c", "a/b/x", false},
		{"a/#", "a/b/c", true},
		{"a/#", "a", true},
		{"#", "a/b/c", true},
		{"#", "a", true},
		{"+", "a", true},
		{"+/b", "a/b", true},
		// Empty levels around slashes are real levels.
		{"a//c", "a//c", true},
		{"a/+/c", "a//c", true},
		// Multi-level only at the end.
		{"a/#/c", "a/b/c", false},
		{"a/b#", "a/b#", false},
	}
	for _, tc := range cases {
		got := MatchTopic(tc.filter, tc.topic)
		if got != tc.want {
			t.Errorf("MatchTopic(%q,%q) = %v, want %v", tc.filter, tc.topic, got, tc.want)
		}
	}
}

// TestSystemTopicWildcardIsolation is the core $SYS escalation guard: '#' and
// '+' must never match a '$'-prefixed system topic.
func TestSystemTopicWildcardIsolation(t *testing.T) {
	// Explicit (filter, topic) expectations. Broad wildcards must never reach
	// a '$'-prefixed topic; a literal '$SYS' prefix may use '#' within its own
	// namespace but cannot escape into the separate '$share' namespace.
	cases := []struct {
		filter, topic string
		want          bool
	}{
		{"#", "$SYS/broker/control/restart", false},
		{"#", "$SYS/broker/clients", false},
		{"#", "$SYS", false},
		{"#", "$share/group/topic", false},
		{"+", "$SYS", false},
		{"+/broker/#", "$SYS/broker/clients", false},
		{"$+/x", "$SYS/x", false},
		{"$SYS/+/control", "$SYS/broker/control/restart", false},
		{"$SYS/+/control", "$SYS/broker/control", true},
		{"$SYS/#", "$SYS/broker/control/restart", true},
		{"$SYS/#", "$SYS/broker/clients", true},
		{"$SYS/#", "$SYS", true},
		{"$SYS/#", "$share/group/topic", false},
	}
	for _, tc := range cases {
		if got := MatchTopic(tc.filter, tc.topic); got != tc.want {
			t.Errorf("MatchTopic(%q,%q)=%v want %v", tc.filter, tc.topic, got, tc.want)
		}
	}

	// Explicit proof the broad wildcards alone never reach '$SYS/...'.
	for _, f := range []string{"#", "+", "$SYS/+/restart"} {
		if MatchTopic(f, "$SYS/broker/control/restart") {
			t.Errorf("filter %q must not match restart topic", f)
		}
	}
	// A wildcard tail after a literal '$SYS' level is permitted within that
	// namespace, because it cannot escape into another '$' namespace.
	if !MatchTopic("$SYS/#", "$SYS/broker/control/restart") {
		t.Error("$SYS/# should match topics under the literal $SYS namespace")
	}
	if MatchTopic("$SYS/#", "$share/group/topic") {
		t.Error("$SYS/# must not escape into the $share namespace")
	}
	// A precise literal-prefix permission does match.
	if !MatchTopic("$SYS/broker/control/restart", "$SYS/broker/control/restart") {
		t.Error("exact system-topic filter should match itself")
	}
}

func TestParseSharedSubscription(t *testing.T) {
	ss, err := ParseSharedSubscription("$share/fleet/telemetry/+/up")
	if err != nil {
		t.Fatalf("valid shared filter: %v", err)
	}
	if ss.ShareName != "fleet" || ss.TopicFilter != "telemetry/+/up" {
		t.Fatalf("parsed shared = %+v", ss)
	}

	bad := []string{
		"$share//a",           // empty share name
		"$share/g",            // missing inner filter
		"$share/+/a",          // wildcard in share name
		"$share/g/$share/h/a", // nested shared
		"telemetry/up",        // not shared
	}
	for _, f := range bad {
		if _, err := ParseSharedSubscription(f); err == nil {
			t.Errorf("ParseSharedSubscription(%q) expected error", f)
		}
	}
	if _, err := ParseSharedSubscription("telemetry/up"); !errors.Is(err, ErrNotSharedSubscription) {
		t.Errorf("non-shared err = %v, want ErrNotSharedSubscription", err)
	}
}

func TestACLCoversFilter(t *testing.T) {
	cases := []struct {
		name      string
		perms     []string
		requested string
		want      bool
	}{
		{"exact", []string{"a/b"}, "a/b", true},
		{"hash-covers-subtree", []string{"a/#"}, "a/b/c", true},
		{"hash-covers-branch", []string{"a/#"}, "a/+", true},
		{"plus-covers-one-level", []string{"a/+/c"}, "a/b/c", true},
		{"plus-not-deeper", []string{"a/+"}, "a/b/c", false},
		{"union-branches-cover-plus", []string{"a/x", "a/y"}, "a/+", false},
		{"sibling-escape", []string{"a/b"}, "a/c", false},
		{"broad-hash", []string{"#"}, "a/b/c", true},
		{"hash-does-not-reach-sys", []string{"#"}, "$SYS/broker", false},
		{"plus-does-not-reach-sys", []string{"+"}, "$SYS", false},
		{"explicit-sys-required", []string{"$SYS/broker/#"}, "$SYS/broker/x", true},
		{"sys-not-covered-by-broad", []string{"a/#", "b/#"}, "$SYS/broker", false},
		{"shared-unwrap-allowed", []string{"telemetry/+"}, "$share/fleet/telemetry/up", true},
		{"shared-unwrap-denied", []string{"telemetry/+"}, "$share/fleet/control/up", false},
		{"shared-sys-denied", []string{"#"}, "$share/fleet/$SYS/x", false},
		{"two-perms-partial", []string{"a/+", "a/b/c/d"}, "a/#", false},
		{"deeper-plus-tail", []string{"a/+/c"}, "a/b/+/c", false},
		{"hash-tail-covers", []string{"a/#"}, "a/b/+/c", true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			acl, err := NewACL(tc.perms)
			if err != nil {
				t.Fatalf("NewACL: %v", err)
			}
			got, err := acl.CoversFilter(tc.requested)
			if err != nil {
				t.Fatalf("CoversFilter: %v", err)
			}
			if got != tc.want {
				t.Fatalf("CoversFilter(%q) perms=%v = %v, want %v",
					tc.requested, tc.perms, got, tc.want)
			}
		})
	}
}

func TestACLAuthorizeDenyError(t *testing.T) {
	acl, _ := NewACL([]string{"devices/+/data"})
	if err := acl.AuthorizeSubscribe("devices/sensor1/data"); err != nil {
		t.Errorf("allowed subscription denied: %v", err)
	}
	if err := acl.AuthorizeSubscribe("$SYS/broker"); !errors.Is(err, ErrFilterNotCovered) {
		t.Errorf("system subscribe err = %v, want ErrFilterNotCovered", err)
	}
	if err := acl.AuthorizePublish("devices/sensor1/data"); err != nil {
		t.Errorf("allowed publish denied: %v", err)
	}
	if err := acl.AuthorizePublish("$SYS/broker"); !errors.Is(err, ErrAccessDenied) {
		t.Errorf("system publish err = %v, want ErrAccessDenied", err)
	}
}

func TestValidateTopicFilters(t *testing.T) {
	valid := []string{"a/b", "a/+/c", "a/#", "#", "+", "$SYS/x", "a//b"}
	for _, f := range valid {
		if err := ValidateTopicFilter(f); err != nil {
			t.Errorf("ValidateTopicFilter(%q) unexpected err %v", f, err)
		}
	}
	invalid := []string{"", "a/#/c", "a/b#", "a/+b"}
	for _, f := range invalid {
		if err := ValidateTopicFilter(f); err == nil {
			t.Errorf("ValidateTopicFilter(%q) expected error", f)
		}
	}
}
