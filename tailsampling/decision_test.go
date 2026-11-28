package tailsampling

import "testing"

func TestDecisionSampled(t *testing.T) {
	cases := map[Decision]bool{
		Sampled:          true,
		InvertSampled:    true,
		NotSampled:       false,
		InvertNotSampled: false,
	}
	for decision, want := range cases {
		if got := decision.Sampled(); got != want {
			t.Fatalf("%s.Sampled() = %v, want %v", decision, got, want)
		}
	}
}

func TestDecisionInvert(t *testing.T) {
	cases := map[Decision]Decision{
		Sampled:          InvertNotSampled,
		NotSampled:       InvertSampled,
		InvertNotSampled: Sampled,
		InvertSampled:    NotSampled,
	}
	for input, want := range cases {
		if got := input.Invert(); got != want {
			t.Fatalf("%s.Invert() = %s, want %s", input, got, want)
		}
		if got := input.Invert().Invert(); got != input {
			t.Fatalf("double invert of %s = %s, want identity", input, got)
		}
	}
}

func TestCombineFourStatePriority(t *testing.T) {
	// InvertNotSampled > Sampled > InvertSampled > NotSampled
	cases := []struct {
		name string
		in   []Decision
		want Decision
	}{
		{"veto beats sampled", []Decision{Sampled, InvertNotSampled}, InvertNotSampled},
		{"sampled beats invert sampled", []Decision{InvertSampled, Sampled}, Sampled},
		{"invert sampled beats not sampled", []Decision{NotSampled, InvertSampled}, InvertSampled},
		{"all states", []Decision{NotSampled, InvertSampled, Sampled, InvertNotSampled}, InvertNotSampled},
		{"defaults to not sampled", []Decision{NotSampled, NotSampled}, NotSampled},
		{"empty combination", nil, NotSampled},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if got := combine(tc.in...); got != tc.want {
				t.Fatalf("combine(%v) = %s, want %s", tc.in, got, tc.want)
			}
		})
	}
}

func TestInvertPolicyProducesVeto(t *testing.T) {
	inner := &stubPolicy{name: "health", decision: Sampled}
	invert, err := NewInvertPolicy("drop-health", inner)
	if err != nil {
		t.Fatal(err)
	}
	trace := &Trace{}
	if got := invert.Evaluate(EvalContext{}, trace); got != InvertNotSampled {
		t.Fatalf("got %s, want InvertNotSampled", got)
	}

	inner.decision = NotSampled
	if got := invert.Evaluate(EvalContext{}, trace); got != InvertSampled {
		t.Fatalf("got %s, want InvertSampled", got)
	}
}
