package tailsampling

import (
	"testing"
	"time"
)

func TestStatusCodePolicy(t *testing.T) {
	id := mustTraceID("0102030405060708090a0b0c0d0e0f10")
	base := time.Unix(100, 0)
	trace := newTrace(id, makeSpan(id, base, base.Add(time.Second), StatusOK, nil), base)
	trace.add(makeSpan(id, base.Add(time.Second), base.Add(2*time.Second), StatusError, nil), base.Add(time.Second))

	errorPolicy := NewStatusCodePolicy("errors", StatusError)
	if got := errorPolicy.Evaluate(EvalContext{}, trace); got != Sampled {
		t.Fatalf("error policy = %s, want Sampled", got)
	}
	okPolicy := NewStatusCodePolicy("ok-only", StatusUnset)
	if got := okPolicy.Evaluate(EvalContext{}, trace); got != NotSampled {
		t.Fatalf("unset policy = %s, want NotSampled", got)
	}
}

func TestLatencyPolicyUsesWholeTraceDuration(t *testing.T) {
	id := mustTraceID("11111111111111111111111111111111")
	base := time.Unix(100, 0)
	// Span 1: [5s, 6s], span 2: [0s, 9s] -> duration 9s regardless of order.
	trace := newTrace(id, makeSpan(id, base.Add(5*time.Second), base.Add(6*time.Second), StatusOK, nil), base)
	trace.add(makeSpan(id, base, base.Add(9*time.Second), StatusOK, nil), base)

	policy := NewLatencyPolicy("slow", 8*time.Second)
	if got := policy.Evaluate(EvalContext{}, trace); got != Sampled {
		t.Fatalf("duration %s evaluated %s, want Sampled", trace.Duration(), got)
	}

	fast := NewLatencyPolicy("very-slow", 10*time.Second)
	if got := fast.Evaluate(EvalContext{}, trace); got != NotSampled {
		t.Fatalf("got %s, want NotSampled", got)
	}
}

func TestStringAttributePolicy(t *testing.T) {
	id := mustTraceID("22222222222222222222222222222222")
	base := time.Unix(100, 0)
	trace := newTrace(id, makeSpan(id, base, base.Add(time.Second), StatusOK, Attrs{"http.path": "/healthz"}), base)

	exact, err := NewStringAttributePolicy("health", "http.path", WithExactValues("/healthz"))
	if err != nil {
		t.Fatal(err)
	}
	if got := exact.Evaluate(EvalContext{}, trace); got != Sampled {
		t.Fatalf("exact match = %s, want Sampled", got)
	}

	inverted, err := NewStringAttributePolicy("drop-health", "http.path",
		WithExactValues("/healthz"), WithInvertMatch())
	if err != nil {
		t.Fatal(err)
	}
	if got := inverted.Evaluate(EvalContext{}, trace); got != InvertNotSampled {
		t.Fatalf("inverted match = %s, want InvertNotSampled", got)
	}

	other := newTrace(mustTraceID("33333333333333333333333333333333"),
		makeSpan(mustTraceID("33333333333333333333333333333333"), base, base.Add(time.Second), StatusOK,
			Attrs{"http.path": "/orders"}), base)
	if got := inverted.Evaluate(EvalContext{}, other); got != InvertSampled {
		t.Fatalf("inverted non-match = %s, want InvertSampled", got)
	}

	regex, err := NewStringAttributePolicy("paths", "http.path", WithRegex(`^/v[0-9]+/`))
	if err != nil {
		t.Fatal(err)
	}
	versioned := newTrace(mustTraceID("44444444444444444444444444444444"),
		makeSpan(mustTraceID("44444444444444444444444444444444"), base, base.Add(time.Second), StatusOK,
			Attrs{"http.path": "/v2/checkout"}), base)
	if got := regex.Evaluate(EvalContext{}, versioned); got != Sampled {
		t.Fatalf("regex match = %s, want Sampled", got)
	}

	if _, err := NewStringAttributePolicy("bad", "k", WithRegex("[")); err == nil {
		t.Fatal("expected invalid regex error")
	}
	if _, err := NewStringAttributePolicy("empty", "k"); err == nil {
		t.Fatal("expected missing matcher error")
	}
}

func TestProbabilisticPolicyDeterministic(t *testing.T) {
	policy, err := NewProbabilisticPolicy("half", 50)
	if err != nil {
		t.Fatal(err)
	}
	id := mustTraceID("abcdefabcdefabcdefabcdefabcdefab")
	base := time.Unix(100, 0)
	trace := newTrace(id, makeSpan(id, base, base.Add(time.Second), StatusOK, nil), base)

	first := policy.Evaluate(EvalContext{}, trace)
	for i := 0; i < 10; i++ {
		if got := policy.Evaluate(EvalContext{}, trace); got != first {
			t.Fatalf("probabilistic decision changed from %s to %s", first, got)
		}
	}

	never, _ := NewProbabilisticPolicy("zero", 0)
	always, _ := NewProbabilisticPolicy("full", 100)
	if got := never.Evaluate(EvalContext{}, trace); got != NotSampled {
		t.Fatalf("0%% policy = %s, want NotSampled", got)
	}
	if got := always.Evaluate(EvalContext{}, trace); got != Sampled {
		t.Fatalf("100%% policy = %s, want Sampled", got)
	}
	if _, err := NewProbabilisticPolicy("bad", 120); err == nil {
		t.Fatal("expected percentage range error")
	}
}

func TestProbabilisticPolicyDistribution(t *testing.T) {
	policy, err := NewProbabilisticPolicy("quarter", 25)
	if err != nil {
		t.Fatal(err)
	}
	base := time.Unix(100, 0)
	sampled := 0
	const total = 2000
	for i := 0; i < total; i++ {
		id := mustTraceID(traceIDHex(i + 1))
		trace := newTrace(id, makeSpan(id, base, base.Add(time.Second), StatusOK, nil), base)
		if policy.Evaluate(EvalContext{}, trace) == Sampled {
			sampled++
		}
	}
	ratio := float64(sampled) / total
	if ratio < 0.20 || ratio > 0.30 {
		t.Fatalf("sampling ratio %.3f outside expected ~0.25 band", ratio)
	}
}

func TestRateLimitingPolicyTokenBucket(t *testing.T) {
	start := time.Unix(1000, 0)
	policy, err := NewRateLimitingPolicy("rps", 2)
	if err != nil {
		t.Fatal(err)
	}
	id := mustTraceID("55555555555555555555555555555555")
	trace := newTrace(id, makeSpan(id, start, start.Add(time.Second), StatusOK, nil), start)

	// Burst capacity equals the configured rate.
	if policy.Evaluate(EvalContext{Now: start}, trace) != Sampled {
		t.Fatal("first token should be available")
	}
	if policy.Evaluate(EvalContext{Now: start}, trace) != Sampled {
		t.Fatal("second burst token should be available")
	}
	if policy.Evaluate(EvalContext{Now: start}, trace) != NotSampled {
		t.Fatal("empty bucket must reject")
	}

	// One second at 2 rps refills two tokens.
	if policy.Evaluate(EvalContext{Now: start.Add(time.Second)}, trace) != Sampled {
		t.Fatal("refilled token should be available")
	}

	zero, err := NewRateLimitingPolicy("zero", 0)
	if err != nil {
		t.Fatal(err)
	}
	if zero.Evaluate(EvalContext{Now: start}, trace) != NotSampled {
		t.Fatal("zero rate must never sample")
	}
}

func traceIDHex(n int) string {
	const digits = "0123456789abcdef"
	out := make([]byte, 32)
	for i := range out {
		out[i] = digits[(n>>(i%28))&0xf]
	}
	return string(out)
}
