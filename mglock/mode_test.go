package mglock

import "testing"

func TestCompatibilityMatrix(t *testing.T) {
	modes := []Mode{IS, IX, S, SIX, X}
	want := [5][5]bool{
		{true, true, true, true, false},     // IS
		{true, true, false, false, false},   // IX
		{true, false, true, false, false},   // S
		{true, false, false, false, false},  // SIX
		{false, false, false, false, false}, // X
	}
	for i, requested := range modes {
		for j, granted := range modes {
			if got := Compatible(requested, granted); got != want[i][j] {
				t.Fatalf("Compatible(%s,%s)=%v want %v", requested, granted, got, want[i][j])
			}
			if Compatible(requested, granted) != Compatible(granted, requested) {
				t.Fatalf("compatibility not symmetric for %s and %s", requested, granted)
			}
		}
	}
}

func TestConvertTable(t *testing.T) {
	cases := []struct {
		held, requested, result Mode
		ok                      bool
	}{
		{IS, IX, IX, true},
		{IS, S, S, true},
		{IS, SIX, SIX, true},
		{IS, X, X, true},
		{IX, S, SIX, true},
		{IX, SIX, SIX, true},
		{IX, X, X, true},
		{S, IX, SIX, true},
		{S, SIX, SIX, true},
		{S, X, X, false}, // classic upgrade, needs Wound-Wait arbitration
		{SIX, X, X, true},
		{X, IS, X, true},
		{X, IX, X, true},
		{X, S, X, true},
		{X, SIX, X, true},
		{X, X, X, true},
	}
	for _, c := range cases {
		got, ok := Convert(c.held, c.requested)
		if ok != c.ok || (ok && got != c.result) {
			t.Fatalf("Convert(%s,%s)=(%s,%v) want (%s,%v)",
				c.held, c.requested, got, ok, c.result, c.ok)
		}
	}
}

func TestModeAndStateStrings(t *testing.T) {
	if got := X.String(); got != "X" {
		t.Fatalf("X.String()=%q", got)
	}
	if got := (TxnState(Wounded)).String(); got != "WOUNDED" {
		t.Fatalf("Wounded.String()=%q", got)
	}
	if got := Row.String(); got != "ROW" {
		t.Fatalf("Row.String()=%q", got)
	}
}
