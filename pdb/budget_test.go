package pdb

import (
	"errors"
	"testing"
)

func minAvail(v IntOrString) *IntOrString   { return &v }
func maxUnavail(v IntOrString) *IntOrString { return &v }

func TestDesiredHealthyMinAvailable(t *testing.T) {
	cases := []struct {
		name     string
		value    IntOrString
		expected int
		want     int
	}{
		{"integer", FromInt(3), 10, 3},
		{"integer zero", FromInt(0), 10, 0},
		{"integer clamps to expected", FromInt(99), 5, 5},
		{"percent 0", FromString("0%"), 10, 0},
		{"percent 100", FromString("100%"), 10, 10},
		// ceil(33% * 7) = ceil(2.31) = 3
		{"percent ceil 33 of 7", FromString("33%"), 7, 3},
		// ceil(1% * 7) = 1: protection even at 1% with few pods
		{"percent ceil 1 of 7", FromString("1%"), 7, 1},
		// ceil(50% * 7) = ceil(3.5) = 4
		{"percent half rounds up", FromString("50%"), 7, 4},
		// ceil(10% * 10) = 1 exactly, no extra rounding
		{"percent exact multiple", FromString("10%"), 10, 1},
		{"percent zero expected", FromString("50%"), 0, 0},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			spec := &PodDisruptionBudgetSpec{MinAvailable: minAvail(tc.value)}
			got, err := desiredHealthy(spec, tc.expected)
			if err != nil {
				t.Fatalf("unexpected error: %v", err)
			}
			if got != tc.want {
				t.Fatalf("desiredHealthy = %d, want %d", got, tc.want)
			}
		})
	}
}

func TestDesiredHealthyMaxUnavailable(t *testing.T) {
	cases := []struct {
		name     string
		value    IntOrString
		expected int
		want     int
	}{
		{"integer", FromInt(2), 10, 8},
		{"integer zero forbids disruption", FromInt(0), 10, 10},
		{"integer larger than expected clamps", FromInt(20), 5, 0},
		{"percent 0 keeps all pods", FromString("0%"), 10, 10},
		{"percent 100 allows all pods", FromString("100%"), 10, 0},
		// ceil(25% * 7) = ceil(1.75) = 2 -> desired 7-2 = 5
		{"percent ceil 25 of 7", FromString("25%"), 7, 5},
		// ceil(1% * 7) = 1 -> desired 6
		{"percent 1 of 7", FromString("1%"), 7, 6},
		// ceil(50% * 7) = 4 -> desired 3
		{"percent half rounds up", FromString("50%"), 7, 3},
		// ceil(10% * 10) = 1 -> desired 9
		{"percent exact multiple", FromString("10%"), 10, 9},
		{"percent zero expected", FromString("50%"), 0, 0},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			spec := &PodDisruptionBudgetSpec{MaxUnavailable: maxUnavail(tc.value)}
			got, err := desiredHealthy(spec, tc.expected)
			if err != nil {
				t.Fatalf("unexpected error: %v", err)
			}
			if got != tc.want {
				t.Fatalf("desiredHealthy = %d, want %d", got, tc.want)
			}
		})
	}
}

func TestDesiredHealthyDefaultOnePercent(t *testing.T) {
	// No thresholds: upstream default maxUnavailable=1%.
	got, err := desiredHealthy(&PodDisruptionBudgetSpec{}, 7)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	// ceil(1% * 7) = 1 -> desired = 6
	if got != 6 {
		t.Fatalf("default desiredHealthy = %d, want 6", got)
	}
}

func TestDesiredHealthyErrors(t *testing.T) {
	cases := []struct {
		name string
		spec *PodDisruptionBudgetSpec
	}{
		{"percent out of range high", &PodDisruptionBudgetSpec{MinAvailable: minAvail(FromString("101%"))}},
		{"percent out of range low", &PodDisruptionBudgetSpec{MaxUnavailable: maxUnavail(FromString("-1%"))}},
		{"malformed percent", &PodDisruptionBudgetSpec{MinAvailable: minAvail(FromString("abc%"))}},
		{"malformed string", &PodDisruptionBudgetSpec{MinAvailable: minAvail(FromString("abc"))}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := desiredHealthy(tc.spec, 10); !errors.Is(err, ErrInvalidSpec) {
				t.Fatalf("expected ErrInvalidSpec, got %v", err)
			}
		})
	}
}

func TestValidateSpec(t *testing.T) {
	both := &PodDisruptionBudgetSpec{
		MinAvailable:   minAvail(FromInt(1)),
		MaxUnavailable: maxUnavail(FromInt(1)),
	}
	if err := validateSpec(both); !errors.Is(err, ErrInvalidSpec) {
		t.Fatalf("both thresholds: expected ErrInvalidSpec, got %v", err)
	}

	badPolicy := &PodDisruptionBudgetSpec{
		MinAvailable:    minAvail(FromInt(1)),
		UnhealthyPolicy: "Bogus",
	}
	if err := validateSpec(badPolicy); !errors.Is(err, ErrInvalidSpec) {
		t.Fatalf("bad policy: expected ErrInvalidSpec, got %v", err)
	}

	badSelector := &PodDisruptionBudgetSpec{
		MinAvailable: minAvail(FromInt(1)),
		Selector: LabelSelector{MatchExpressions: []LabelSelectorRequirement{{
			Key: "app", Operator: "BogusOp",
		}}},
	}
	if err := validateSpec(badSelector); !errors.Is(err, ErrInvalidSpec) {
		t.Fatalf("bad selector: expected ErrInvalidSpec, got %v", err)
	}
}

func TestCeilPercentageExact(t *testing.T) {
	cases := []struct {
		pct, total, want int
	}{
		{0, 10, 0},
		{100, 10, 10},
		{1, 7, 1},
		{33, 7, 3},
		{50, 7, 4},
		{25, 7, 2},
		{99, 3, 3},
		{1, 0, 0},
	}
	for _, tc := range cases {
		if got := ceilPercentage(tc.pct, tc.total); got != tc.want {
			t.Fatalf("ceilPercentage(%d,%d) = %d, want %d", tc.pct, tc.total, got, tc.want)
		}
	}
}
