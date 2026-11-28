package tailsampling

import (
	"time"
)

func mustTraceID(hex string) TraceID {
	id, err := ParseTraceID(hex)
	if err != nil {
		panic(err)
	}
	return id
}

func spanID(byteValue byte) SpanID {
	var id SpanID
	id[7] = byteValue
	return id
}

func makeSpan(id TraceID, start, end time.Time, status StatusCode, attrs Attrs) *Span {
	return &Span{
		TraceID:    id,
		SpanID:     spanID(byte(start.Second() + end.Second())),
		StartTime:  start,
		EndTime:    end,
		StatusCode: status,
		Attributes: attrs,
	}
}

type recordedTrace struct {
	trace    *Trace
	decision Decision
}

type recordingSink struct {
	traces    []recordedTrace
	lateSpans []recordedTrace
}

func (s *recordingSink) ConsumeTrace(trace *Trace, decision Decision) {
	s.traces = append(s.traces, recordedTrace{trace: trace, decision: decision})
}

func (s *recordingSink) ConsumeLateSpan(span *Span, decision Decision) {
	s.lateSpans = append(s.lateSpans, recordedTrace{
		trace:    &Trace{ID: span.TraceID, spans: []*Span{span}},
		decision: decision,
	})
}

func (s *recordingSink) traceIDs() []TraceID {
	ids := make([]TraceID, 0, len(s.traces))
	for _, item := range s.traces {
		ids = append(ids, item.trace.ID)
	}
	return ids
}

func (s *recordingSink) lateSpanCount() int {
	return len(s.lateSpans)
}

type stubPolicy struct {
	name     string
	decision Decision
	calls    int
}

func (p *stubPolicy) Evaluate(_ EvalContext, _ *Trace) Decision {
	p.calls++
	return p.decision
}

func (p *stubPolicy) Name() string {
	return p.name
}

func testConfig(policies []Policy, sink Sink) Config {
	clock := NewVirtualClock(time.Unix(1000, 0))
	return Config{
		Policies:            policies,
		DecisionWait:        30 * time.Second,
		NumTraces:           4,
		SampledCacheSize:    2,
		NonSampledCacheSize: 2,
		Clock:               clock,
		Sink:                sink,
	}
}
