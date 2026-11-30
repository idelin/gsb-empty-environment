package tailsampling

import (
	"fmt"
	"strings"
	"testing"
)

const (
	validTraceParent = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01"
	validTraceID     = "4bf92f3577b34da6a3ce929d0e0e4736"
	validParentID    = "00f067aa0ba902b7"
)

func TestParseTraceContextValid(t *testing.T) {
	tc, err := ParseTraceContext(validTraceParent, "congo=t61rcWkgMzE,rojo=00f067aa0ba902b7")
	if err != nil {
		t.Fatalf("ParseTraceContext: %v", err)
	}
	if tc.Version != "00" {
		t.Fatalf("version = %q", tc.Version)
	}
	if tc.TraceIDHex() != validTraceID {
		t.Fatalf("trace-id = %q", tc.TraceIDHex())
	}
	if tc.ParentIDHex() != validParentID {
		t.Fatalf("parent-id = %q", tc.ParentIDHex())
	}
	if !tc.Sampled() || tc.Flags != 0x01 {
		t.Fatalf("flags = %#x, sampled = %v", tc.Flags, tc.Sampled())
	}
	if got := tc.TraceStateString(); got != "congo=t61rcWkgMzE,rojo=00f067aa0ba902b7" {
		t.Fatalf("tracestate = %q", got)
	}
	if tc.TraceParent() != validTraceParent {
		t.Fatalf("round-trip traceparent = %q", tc.TraceParent())
	}
	if len(tc.TraceState) != 2 || tc.TraceState[0].Key != "congo" || tc.TraceState[1].Key != "rojo" {
		t.Fatalf("tracestate order was not preserved: %#v", tc.TraceState)
	}
}

func TestParseTraceParentRejectsInvalid(t *testing.T) {
	zeroTrace := "00-" + strings.Repeat("0", 32) + "-" + validParentID + "-01"
	zeroParent := "00-" + validTraceID + "-" + strings.Repeat("0", 16) + "-01"
	upper := strings.ToUpper(validTraceParent)

	cases := []struct {
		name string
		in   string
	}{
		{"empty", ""},
		{"short", "00-deadbeef-00f067aa0ba902b7-01"},
		{"bad separators", "00_4bf92f3577b34da6a3ce929d0e0e4736_00f067aa0ba902b7-01"},
		{"future version", "01-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01"},
		{"forbidden version ff", "ff-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01"},
		{"uppercase", upper},
		{"zero trace-id", zeroTrace},
		{"zero parent-id", zeroParent},
		{"non-hex trace-id", "00-zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz-00f067aa0ba902b7-01"},
		{"non-hex flags", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-0g"},
		{"leading space", " " + validTraceParent},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			if _, err := ParseTraceParent(test.in); err == nil {
				t.Fatalf("expected error for %q", test.in)
			}
		})
	}
}

func TestTraceFlagsArePreserved(t *testing.T) {
	parent := "00-" + validTraceID + "-" + validParentID + "-03"
	tc, err := ParseTraceParent(parent)
	if err != nil {
		t.Fatalf("ParseTraceParent: %v", err)
	}
	if tc.Flags != 0x03 {
		t.Fatalf("flags = %#x", tc.Flags)
	}
	if !tc.Sampled() {
		t.Fatalf("sampled flag should be set")
	}
	if got := tc.TraceParent(); got != parent {
		t.Fatalf("round-trip = %q, want %q", got, parent)
	}
}

func TestNormalizeTraceParent(t *testing.T) {
	upper := strings.ToUpper(validTraceParent)
	got, err := NormalizeTraceParent("  " + upper + "\n")
	if err != nil {
		t.Fatalf("NormalizeTraceParent: %v", err)
	}
	if got != validTraceParent {
		t.Fatalf("normalized = %q, want %q", got, validTraceParent)
	}
}

func TestTraceStateOrderingAndLimit(t *testing.T) {
	parts := make([]string, maxTraceStateItems)
	for i := 0; i < maxTraceStateItems; i++ {
		parts[i] = fmt.Sprintf("vendor%d=value%d", i, i)
	}
	header := strings.Join(parts, ",")
	members, err := ParseTraceState(header)
	if err != nil {
		t.Fatalf("32 members should parse: %v", err)
	}
	if len(members) != maxTraceStateItems {
		t.Fatalf("members = %d", len(members))
	}
	for i, member := range members {
		want := fmt.Sprintf("vendor%d", i)
		if member.Key != want {
			t.Fatalf("member %d key = %q, want %q", i, member.Key, want)
		}
	}

	tooMany := append(parts, "extra=value")
	if _, err := ParseTraceState(strings.Join(tooMany, ",")); err == nil {
		t.Fatal("33 members should be rejected")
	}
}

func TestTraceStateRejectsInvalidMembers(t *testing.T) {
	overlongValue := strings.Repeat("x", maxTraceStateValue+1)
	cases := []struct {
		name string
		in   string
	}{
		{"empty member", "a=1,,b=2"},
		{"trailing comma", "a=1,"},
		{"missing equals", "a"},
		{"empty value", "a="},
		{"empty key", "=1"},
		{"uppercase key", "A=1"},
		{"space around equals", "a =1"},
		{"leading space in value", "a= 1"},
		{"duplicate key", "a=1,a=2"},
		{"comma in value", `a="x,y"`},
		{"overlong value", "a=" + overlongValue},
		{"invalid tenant", "@sys=1"},
		{"uppercase tenant", "Tenant@system=1"},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			if _, err := ParseTraceState(test.in); err == nil {
				t.Fatalf("expected error for %q", test.in)
			}
		})
	}
}

func TestTraceStateMultiTenantAndWhitespace(t *testing.T) {
	members, err := ParseTraceState(" tenant@system=vendor-value , 1tenant@sys2=x")
	if err != nil {
		t.Fatalf("ParseTraceState: %v", err)
	}
	if len(members) != 2 {
		t.Fatalf("members = %d", len(members))
	}
	if members[0].Key != "tenant@system" || members[0].Value != "vendor-value" {
		t.Fatalf("member 0 = %#v", members[0])
	}
	if members[1].Key != "1tenant@sys2" || members[1].Value != "x" {
		t.Fatalf("member 1 = %#v", members[1])
	}
}

func TestParseIDs(t *testing.T) {
	if _, err := ParseTraceID(validTraceID); err != nil {
		t.Fatalf("ParseTraceID: %v", err)
	}
	if _, err := ParseSpanID(validParentID); err != nil {
		t.Fatalf("ParseSpanID: %v", err)
	}
	if _, err := ParseTraceID(strings.Repeat("0", 32)); err == nil {
		t.Fatal("all-zero trace-id should fail")
	}
	if _, err := ParseSpanID(strings.Repeat("0", 16)); err == nil {
		t.Fatal("all-zero span-id should fail")
	}
}
