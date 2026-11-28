package tailsampling

import (
	"testing"
	"time"
)

func TestAndPolicy(t *testing.T) {
	start := time.Unix(100, 0)
	id := mustTraceID("66666666666666666666666666666666")
	trace := newTrace(id, makeSpan(id, start, start.Add(2*time.Second), StatusError, Attrs{"env": "prod"}), start)

	slow := NewLatencyPolicy("slow", time.Second)
	errors := NewStatusCodePolicy("errors", StatusError)
	both, err := NewAndPolicy("slow-errors", slow, errors)
	if err != nil {
		t.Fatal(err)
	}
	if got := both.Evaluate(EvalContext{Now: start}, trace); got != Sampled {
		t.Fatalf("matching AND = %s, want Sampled", got)
	}

	fast := NewLatencyPolicy("faster", 10*time.Second)
	notMatching, err := NewAndPolicy("fast-errors", fast, errors)
	if err != nil {
		t.Fatal(err)
	}
	if got := notMatching.Evaluate(EvalContext{Now: start}, trace); got != NotSampled {
		t.Fatalf("non-matching AND = %s, want NotSampled", got)
	}

	// A veto inside AND must propagate instead of collapsing to NotSampled.
	invert, err := NewInvertPolicy("veto", slow)
	if err != nil {
		t.Fatal(err)
	}
	vetoAnd, err := NewAndPolicy("veto-and", invert, errors)
	if err != nil {
		t.Fatal(err)
	}
	if got := vetoAnd.Evaluate(EvalContext{Now: start}, trace); got != InvertNotSampled {
		t.Fatalf("AND veto = %s, want InvertNotSampled", got)
	}

	if _, err := NewAndPolicy("empty"); err == nil {
		t.Fatal("expected empty sub-policy error")
	}
	if _, err := NewAndPolicy("nil", nil); err == nil {
		t.Fatal("expected nil policy error")
	}
}

func TestCompositeRateAllocation(t *testing.T) {
	start := time.Unix(1000, 0)
	ctx := EvalContext{Now: start}

	errorPolicy := NewStatusCodePolicy("errors", StatusError)
	latencyPolicy := NewLatencyPolicy("slow", time.Second)
	composite, err := NewCompositePolicy("mix", 10,
		CompositeSubPolicy{Policy: errorPolicy, RateAllocation: 60},
		CompositeSubPolicy{Policy: latencyPolicy, RateAllocation: 40},
	)
	if err != nil {
		t.Fatal(err)
	}

	errorTrace := newTrace(mustTraceID("70000000000000000000000000000001"),
		makeSpan(mustTraceID("70000000000000000000000000000001"), start, start.Add(time.Millisecond), StatusError, nil), start)
	slowTrace := newTrace(mustTraceID("70000000000000000000000000000002"),
		makeSpan(mustTraceID("70000000000000000000000000000002"), start, start.Add(2*time.Second), StatusOK, nil), start)

	// 60% of 10 spans/s -> a 6-token bucket for the error policy.
	errorAccepted := 0
	for i := 0; i < 10; i++ {
		if composite.Evaluate(ctx, errorTrace).Sampled() {
			errorAccepted++
		}
	}
	if errorAccepted != 6 {
		t.Fatalf("error bucket accepted %d, want 6", errorAccepted)
	}

	// 40% of 10 spans/s -> a 4-token bucket, independent of the first bucket.
	slowAccepted := 0
	for i := 0; i < 10; i++ {
		if composite.Evaluate(ctx, slowTrace).Sampled() {
			slowAccepted++
		}
	}
	if slowAccepted != 4 {
		t.Fatalf("latency bucket accepted %d, want 4", slowAccepted)
	}

	// Refill after one virtual second restores the smaller bucket to capacity.
	refilled := composite.Evaluate(EvalContext{Now: start.Add(time.Second)}, slowTrace)
	if refilled != Sampled {
		t.Fatalf("refilled composite = %s, want Sampled", refilled)
	}
}

func TestCompositeFallbackAndValidation(t *testing.T) {
	start := time.Unix(1000, 0)
	id := mustTraceID("80000000000000000000000000000001")
	okTrace := newTrace(id, makeSpan(id, start, start.Add(time.Millisecond), StatusOK, nil), start)

	latency := NewLatencyPolicy("slow", time.Second)
	composite, err := NewCompositePolicy("only-slow", 10,
		CompositeSubPolicy{Policy: latency, RateAllocation: 100},
	)
	if err != nil {
		t.Fatal(err)
	}
	if got := composite.Evaluate(EvalContext{Now: start}, okTrace); got != NotSampled {
		t.Fatalf("non-matching composite = %s, want NotSampled", got)
	}

	if _, err := NewCompositePolicy("bad-rate", -1,
		CompositeSubPolicy{Policy: latency, RateAllocation: 100}); err == nil {
		t.Fatal("expected negative rate error")
	}
	if _, err := NewCompositePolicy("bad-alloc", 10,
		CompositeSubPolicy{Policy: latency, RateAllocation: 101}); err == nil {
		t.Fatal("expected allocation range error")
	}
	if _, err := NewCompositePolicy("over-allocated", 10,
		CompositeSubPolicy{Policy: latency, RateAllocation: 60},
		CompositeSubPolicy{Policy: latency, RateAllocation: 60},
	); err == nil {
		t.Fatal("expected allocation sum error")
	}
}
