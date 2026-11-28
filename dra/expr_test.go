package dra

import (
	"errors"
	"testing"
)

func testAttrs() map[string]Attribute {
	return map[string]Attribute{
		"model":             StringAttr("A100"),
		"memory":            IntAttr(80),
		"healthy":           BoolAttr(true),
		"driver":            SemverAttr("550.54.14"),
		"nvlink.domain":     StringAttr("nvl0"),
		"vendor.name":       StringAttr("acme"),
		"example.com/model": StringAttr("x"),
	}
}

func TestExpressionEval(t *testing.T) {
	attrs := testAttrs()
	capacity := map[string]int64{"bandwidth": 100}
	tests := []struct {
		expr string
		want bool
	}{
		{`model == "A100"`, true},
		{`model != "H100"`, true},
		{`model in ["H100", "A100"]`, true},
		{`"A100" in ["H100"]`, false},
		{`"H100" not in ["A100"]`, true},
		{`memory in [80, 96]`, true},
		{`memory >= 80 && memory < 100`, true},
		{`memory + 20 == 100`, true},
		{`memory * 2 - 60 == 100`, true},
		{`memory / 20 == 4`, true},
		{`memory % 3 == 2`, true},
		{`healthy && !false`, true},
		{`!healthy || false`, false},
		{`driver >= semver("550.0.0") && driver < semver("551.0.0")`, true},
		{`driver >= "550.0.0"`, true},
		{`driver == "550.54.14+build.7"`, true},
		{`nvlink.domain == "nvl0"`, true},
		{`attributes["nvlink.domain"] == "nvl0"`, true},
		{`attr["vendor.name"] == "acme"`, true},
		{`attributes["example.com/model"] == "x"`, true},
		{`capacity.bandwidth == 100`, true},
		{`capacity["bandwidth"] >= 50`, true},
		{`bandwidth == 100`, true},
		{`device.capacity.bandwidth == 100`, true},
		{`has("model")`, true},
		{`has(model)`, true},
		{`has(attributes["nvlink.domain"])`, true},
		{`has("missing")`, false},
		{`has(capacity.bandwidth)`, true},
		{`string(memory) == "80"`, true},
		{`int("80") == memory`, true},
		{`false && missing == 1`, false},
		{`true || missing == 1`, true},
		{`(model == "A100" || model == "H100") && memory >= 40`, true},
	}
	for _, tt := range tests {
		t.Run(tt.expr, func(t *testing.T) {
			got, err := EvalSelector(tt.expr, attrs, capacity)
			if err != nil {
				t.Fatalf("EvalSelector(%q) error: %v", tt.expr, err)
			}
			if got != tt.want {
				t.Fatalf("EvalSelector(%q) = %v, want %v", tt.expr, got, tt.want)
			}
		})
	}
}

func TestExpressionErrors(t *testing.T) {
	attrs := testAttrs()
	tests := []string{
		`missing == 1`,
		`model > 1`,
		`memory in 5`,
		`"x" + 1`,
		`memory`,
		`model ==`,
		`nope(1)`,
		`memory +`,
		`"unterminated`,
		`memory & 1`,
		`driver > semver("not-a-version")`,
	}
	for _, expr := range tests {
		t.Run(expr, func(t *testing.T) {
			if _, err := EvalSelector(expr, attrs, nil); err == nil {
				t.Fatalf("EvalSelector(%q) succeeded, want error", expr)
			} else if !errors.Is(err, ErrExpression) {
				t.Fatalf("error %v does not wrap ErrExpression", err)
			}
		})
	}
}

func TestExpressionSemverPrecedence(t *testing.T) {
	attrs := map[string]Attribute{"driver": SemverAttr("1.0.0-alpha.11")}
	checks := []struct {
		expr string
		want bool
	}{
		{`driver < semver("1.0.0-alpha.2")`, false},
		{`driver > semver("1.0.0-alpha.2")`, true},
		{`driver < "1.0.0"`, true},
		{`driver == "1.0.0-alpha.11+other"`, true},
	}
	for _, check := range checks {
		got, err := EvalSelector(check.expr, attrs, nil)
		if err != nil {
			t.Fatalf("EvalSelector(%q) error: %v", check.expr, err)
		}
		if got != check.want {
			t.Fatalf("EvalSelector(%q) = %v, want %v", check.expr, got, check.want)
		}
	}
}

func TestExpressionSource(t *testing.T) {
	expr, err := CompileExpression(`model == "A100"`)
	if err != nil {
		t.Fatal(err)
	}
	if expr.Source() != `model == "A100"` {
		t.Fatalf("Source() = %q", expr.Source())
	}
}
