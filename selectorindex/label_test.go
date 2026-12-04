package selectorindex_test

import (
	"errors"
	"strings"
	"testing"

	"prescreen.local/ps-de41e7bc96/selectorindex"
)

func TestParseLabelSelectorValidSyntax(t *testing.T) {
	t.Parallel()

	tests := []struct {
		name       string
		expression string
		wantCount  int
		wantKey    string
		wantOp     selectorindex.LabelOperator
		wantValue  string
		wantSet    string
	}{
		{name: "empty", expression: "", wantCount: 0},
		{name: "whitespace", expression: "   \n\t", wantCount: 0},
		{name: "existence", expression: "app", wantCount: 1, wantKey: "app", wantOp: selectorindex.LabelOpExists},
		{name: "does not exist", expression: "!app", wantCount: 1, wantKey: "app", wantOp: selectorindex.LabelOpDoesNotExist},
		{name: "single equals", expression: "app=prod", wantCount: 1, wantKey: "app", wantOp: selectorindex.LabelOpEqual, wantValue: "prod"},
		{name: "double equals", expression: "app==prod", wantCount: 1, wantKey: "app", wantOp: selectorindex.LabelOpDoubleEqual, wantValue: "prod"},
		{name: "not equals", expression: "app!=prod", wantCount: 1, wantKey: "app", wantOp: selectorindex.LabelOpNotEqual, wantValue: "prod"},
		{name: "empty equals value", expression: "app=", wantCount: 1, wantKey: "app", wantOp: selectorindex.LabelOpEqual, wantValue: ""},
		{name: "qualified key", expression: "example.com/team=platform-1", wantCount: 1, wantKey: "example.com/team", wantOp: selectorindex.LabelOpEqual, wantValue: "platform-1"},
		{name: "in set", expression: "tier in (frontend, backend)", wantCount: 1, wantKey: "tier", wantOp: selectorindex.LabelOpIn, wantSet: "frontend,backend"},
		{name: "not in set", expression: "tier notin (frontend, backend)", wantCount: 1, wantKey: "tier", wantOp: selectorindex.LabelOpNotIn, wantSet: "frontend,backend"},
		{name: "mixed whitespace", expression: " app = prod , example.com/team in (a, b) ", wantCount: 2, wantKey: "app", wantOp: selectorindex.LabelOpEqual, wantValue: "prod"},
		{name: "no spaces around set", expression: "tier in(a,b)", wantCount: 1, wantKey: "tier", wantOp: selectorindex.LabelOpIn, wantSet: "a,b"},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			t.Parallel()
			selector, err := selectorindex.ParseLabelSelector(tt.expression)
			if err != nil {
				t.Fatalf("ParseLabelSelector() error = %v", err)
			}
			if len(selector.Requirements) != tt.wantCount {
				t.Fatalf("requirements = %d, want %d (%#v)", len(selector.Requirements), tt.wantCount, selector.Requirements)
			}
			if tt.wantCount == 0 {
				if !selector.Matches(nil) {
					t.Fatal("empty selector must match nil labels")
				}
				return
			}
			requirement := selector.Requirements[0]
			if got := requirement.Key.String(); got != tt.wantKey {
				t.Errorf("key = %q, want %q", got, tt.wantKey)
			}
			if requirement.Operator != tt.wantOp {
				t.Errorf("operator = %q, want %q", requirement.Operator, tt.wantOp)
			}
			if tt.wantValue != "" || tt.wantOp == selectorindex.LabelOpEqual {
				if len(requirement.Values) != 1 || requirement.Values[0] != tt.wantValue {
					t.Errorf("value = %#v, want [%q]", requirement.Values, tt.wantValue)
				}
			}
			if tt.wantOp == selectorindex.LabelOpIn || tt.wantOp == selectorindex.LabelOpNotIn {
				if got := strings.Join(requirement.Values, ","); got != tt.wantSet {
					t.Errorf("set values = %q, want %q", got, tt.wantSet)
				}
			}
		})
	}
}

func TestParseLabelSelectorInvalidSyntaxAndKeys(t *testing.T) {
	t.Parallel()

	invalid := []string{
		"app prod",
		"app=prod,",
		"! ",
		"app!",
		"/name=value",
		"prefix/=value",
		"prefix/",
		"EXAMPLE.COM/name=value",
		"example.com/" + strings.Repeat("a", 64),
		strings.Repeat("a", 254) + "/name=value",
		"app=-prod",
		"app=" + strings.Repeat("a", 64),
		"app in ()",
		"app in (a,,b)",
		"app in (a,)",
		"app in (a",
		"app in (-a)",
		"app=prod extra",
		"app==prod,",
	}

	for _, expression := range invalid {
		t.Run(expression, func(t *testing.T) {
			t.Parallel()
			selector, err := selectorindex.ParseLabelSelector(expression)
			if err == nil {
				t.Fatalf("ParseLabelSelector(%q) = %#v, expected error", expression, selector)
			}
			var parseErr *selectorindex.ParseError
			if !errors.As(err, &parseErr) {
				t.Fatalf("error %v is not *ParseError", err)
			}
		})
	}
}

func TestLabelKeyAndValueBoundaries(t *testing.T) {
	t.Parallel()

	if _, err := selectorindex.ParseLabelKey(strings.Repeat("a", 63)); err != nil {
		t.Fatalf("63-char name should be valid: %v", err)
	}
	if _, err := selectorindex.ParseLabelKey(strings.Repeat("a", 64)); err == nil {
		t.Fatal("64-char name should be invalid")
	}
	if _, err := selectorindex.ParseLabelKey(strings.Repeat("a", 253) + "/name"); err != nil {
		t.Fatalf("253-char prefix should be valid: %v", err)
	}
	if _, err := selectorindex.ParseLabelKey(strings.Repeat("a", 254) + "/name"); err == nil {
		t.Fatal("254-char prefix should be invalid")
	}
	if err := selectorindex.ValidateLabelValue(""); err != nil {
		t.Fatalf("empty label value should be valid: %v", err)
	}
	if err := selectorindex.ValidateLabelValue(strings.Repeat("a", 63)); err != nil {
		t.Fatalf("63-char value should be valid: %v", err)
	}
	if err := selectorindex.ValidateLabelValue(strings.Repeat("a", 64)); err == nil {
		t.Fatal("64-char value should be invalid")
	}
}

func TestLabelSelectorContradictionDetection(t *testing.T) {
	t.Parallel()

	contradictions := []string{
		"env=prod,env!=prod",
		"env=prod,env=dev",
		"tier in (a),tier notin (a)",
		"tier in (a,b),tier in (c,d)",
		"k in (a,b),k!=a,k!=b",
		"!k,k",
		"k!=x,!k",
		"example.com/a=v,example.com/a!=v",
	}
	for _, expression := range contradictions {
		t.Run(expression, func(t *testing.T) {
			t.Parallel()
			selector, err := selectorindex.ParseLabelSelector(expression)
			if err != nil {
				t.Fatalf("valid syntax should parse: %v", err)
			}
			if !selector.IsContradictory() {
				t.Fatalf("expected contradiction for %q; got %#v", expression, selector.Contradictions())
			}
			if selector.Matches(map[string]string{"k": "anything"}) {
				t.Fatal("contradictory selector must never match")
			}
			checked, err := selectorindex.ParseLabelSelectorChecked(expression)
			if checked == nil {
				t.Fatal("checked parser should return selector even on contradiction")
			}
			if !errors.Is(err, selectorindex.ErrContradictory) {
				t.Fatalf("checked error = %v, want ErrContradictory", err)
			}
		})
	}

	compatible := []string{
		"env=prod,env in (prod,dev)",
		"tier in (a,b),tier notin (b)",
		"!missing,missing notin (a)",
		"k in (a,b),k!=a",
		"app=web,team=core",
	}
	for _, expression := range compatible {
		t.Run("compatible/"+expression, func(t *testing.T) {
			t.Parallel()
			selector, err := selectorindex.ParseLabelSelectorChecked(expression)
			if err != nil {
				t.Fatalf("expected compatible selector: %v", err)
			}
			if selector.IsContradictory() {
				t.Fatalf("unexpected contradiction: %#v", selector.Contradictions())
			}
		})
	}

	absentOnly := selectorindex.MustParseSelector("!missing,missing notin (a)", "")
	if !absentOnly.Label.Matches(nil) {
		t.Fatal("absent key satisfies !key and notin")
	}
	presentOutside := selectorindex.MustParseSelector("missing notin (a)", "")
	if !presentOutside.Label.Matches(map[string]string{"missing": "b"}) {
		t.Fatal("value outside NotIn set should match")
	}
	if presentOutside.Label.Matches(map[string]string{"missing": "a"}) {
		t.Fatal("value inside NotIn set should not match")
	}
}

func TestLabelSelectorMatchingSemantics(t *testing.T) {
	t.Parallel()

	tests := []struct {
		name   string
		expr   string
		labels map[string]string
		want   bool
	}{
		{name: "nil selector via empty", expr: "", labels: nil, want: true},
		{name: "exists present", expr: "app", labels: map[string]string{"app": "web"}, want: true},
		{name: "exists absent", expr: "app", labels: map[string]string{"other": "x"}, want: false},
		{name: "not exists absent", expr: "!app", labels: map[string]string{"other": "x"}, want: true},
		{name: "not exists present", expr: "!app", labels: map[string]string{"app": "web"}, want: false},
		{name: "equal match", expr: "app=prod", labels: map[string]string{"app": "prod"}, want: true},
		{name: "equal mismatch", expr: "app=prod", labels: map[string]string{"app": "dev"}, want: false},
		{name: "equal absent", expr: "app=prod", labels: nil, want: false},
		{name: "double equal", expr: "app==prod", labels: map[string]string{"app": "prod"}, want: true},
		{name: "not equal different", expr: "app!=prod", labels: map[string]string{"app": "dev"}, want: true},
		{name: "not equal same", expr: "app!=prod", labels: map[string]string{"app": "prod"}, want: false},
		{name: "not equal absent requires key", expr: "app!=prod", labels: nil, want: false},
		{name: "in member", expr: "tier in (frontend,backend)", labels: map[string]string{"tier": "frontend"}, want: true},
		{name: "in nonmember", expr: "tier in (frontend,backend)", labels: map[string]string{"tier": "devops"}, want: false},
		{name: "in absent", expr: "tier in (frontend)", labels: nil, want: false},
		{name: "notin member", expr: "tier notin (frontend,backend)", labels: map[string]string{"tier": "ops"}, want: true},
		{name: "notin excluded", expr: "tier notin (frontend,backend)", labels: map[string]string{"tier": "frontend"}, want: false},
		{name: "notin absent matches", expr: "tier notin (frontend)", labels: nil, want: true},
		{name: "conjunction", expr: "app=web,tier in (front,back),!deprecated", labels: map[string]string{"app": "web", "tier": "back"}, want: true},
		{name: "conjunction fails", expr: "app=web,tier in (front,back),!deprecated", labels: map[string]string{"app": "web", "tier": "back", "deprecated": "true"}, want: false},
		{name: "contradiction", expr: "env=prod,env!=prod", labels: map[string]string{"env": "prod"}, want: false},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			t.Parallel()
			selector, err := selectorindex.ParseLabelSelector(tt.expr)
			if err != nil {
				t.Fatalf("ParseLabelSelector() error = %v", err)
			}
			if got := selector.Matches(tt.labels); got != tt.want {
				t.Fatalf("Matches(%v) = %v, want %v", tt.labels, got, tt.want)
			}
		})
	}
}
