package tailsampling

// Sink receives retained traces and late spans routed by the decision cache.
//
// A single synchronous implementation keeps the engine free of goroutines and
// external dependencies; production code can wrap an OTLP exporter here.
type Sink interface {
	// ConsumeTrace receives every span of a retained, fully decided trace.
	ConsumeTrace(trace *Trace, decision Decision)
	// ConsumeLateSpan receives a retained span arriving after the decision.
	ConsumeLateSpan(span *Span, decision Decision)
}

// SinkFuncs adapts plain functions into a Sink. Nil callbacks are ignored.
type SinkFuncs struct {
	OnTrace    func(trace *Trace, decision Decision)
	OnLateSpan func(span *Span, decision Decision)
}

// ConsumeTrace calls OnTrace when configured.
func (s SinkFuncs) ConsumeTrace(trace *Trace, decision Decision) {
	if s.OnTrace != nil {
		s.OnTrace(trace, decision)
	}
}

// ConsumeLateSpan calls OnLateSpan when configured.
func (s SinkFuncs) ConsumeLateSpan(span *Span, decision Decision) {
	if s.OnLateSpan != nil {
		s.OnLateSpan(span, decision)
	}
}

// noopSink is the default destination that discards everything.
type noopSink struct{}

func (noopSink) ConsumeTrace(*Trace, Decision)   {}
func (noopSink) ConsumeLateSpan(*Span, Decision) {}
