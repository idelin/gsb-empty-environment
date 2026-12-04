package gatewayapi_test

import (
	"testing"

	"prescreen.local/ps-c93505fb53/gatewayapi"
)

func TestHostnameIntersectionStrictSingleLabel(t *testing.T) {
	tests := []struct {
		name        string
		route       string
		listener    string
		want        string
		wantAllowed bool
	}{
		{name: "exact equal", route: "api.example.com", listener: "api.example.com", want: "api.example.com", wantAllowed: true},
		{name: "route exact intersects listener wildcard", route: "api.example.com", listener: "*.example.com", want: "api.example.com", wantAllowed: true},
		{name: "route wildcard intersects listener exact", route: "*.example.com", listener: "api.example.com", want: "api.example.com", wantAllowed: true},
		{name: "same wildcard", route: "*.example.com", listener: "*.example.com", want: "*.example.com", wantAllowed: true},
		{name: "wildcard is case insensitive", route: "*.Example.COM", listener: "API.Example.COM", want: "api.example.com", wantAllowed: true},
		{name: "different wildcard suffix", route: "*.example.com", listener: "*.other.example", want: "", wantAllowed: false},
		{name: "apex does not match wildcard", route: "example.com", listener: "*.example.com", want: "", wantAllowed: false},
		{name: "multi level domain does not match single label wildcard", route: "a.b.example.com", listener: "*.example.com", want: "", wantAllowed: false},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			got, ok := gatewayapi.HostnameIntersection(tt.route, tt.listener)
			if ok != tt.wantAllowed {
				t.Fatalf("HostnameIntersection(%q, %q) ok=%v, want %v", tt.route, tt.listener, ok, tt.wantAllowed)
			}
			if ok && got != tt.want {
				t.Fatalf("intersection=%q, want %q", got, tt.want)
			}
		})
	}

	if !gatewayapi.HostnameMatches("*.example.com", "web.example.com") {
		t.Fatal("strict wildcard must match one left label")
	}
	if gatewayapi.HostnameMatches("*.example.com", "web.api.example.com") {
		t.Fatal("strict single-label wildcard must not match multiple labels")
	}
	if gatewayapi.HostnameMatches("*.example.com", "example.com") {
		t.Fatal("wildcard must not match its apex suffix")
	}
}

func TestSelectorMatchesExpressionOperators(t *testing.T) {
	labels := map[string]string{"team": "platform", "env": "prod"}
	selector := gatewayapi.LabelSelector{
		MatchLabels: map[string]string{"env": "prod"},
		MatchExpressions: []gatewayapi.LabelSelectorRequirement{
			{Key: "team", Operator: "In", Values: []string{"platform", "core"}},
			{Key: "region", Operator: "DoesNotExist"},
		},
	}
	if !gatewayapi.SelectorMatches(selector, labels) {
		t.Fatal("selector with matching labels and expressions should match")
	}

	selector.MatchExpressions[1] = gatewayapi.LabelSelectorRequirement{Key: "region", Operator: "Exists"}
	if gatewayapi.SelectorMatches(selector, labels) {
		t.Fatal("Exists expression should fail when label absent")
	}
}
