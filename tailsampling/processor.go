package tailsampling

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// Config configures the tail sampling processor.
type Config struct {
	// Policies are combined with the strict four-state priority.
	Policies []Policy
	// DecisionWait is how long a trace stays pending before a Tick decides it.
	DecisionWait time.Duration
	// NumTraces bounds simultaneously pending traces. When full, the oldest
	// pending trace is decided immediately using the spans received so far.
	NumTraces int
	// SampledCacheSize bounds retained decisions consulted by late spans.
	SampledCacheSize int
	// NonSampledCacheSize bounds dropped decisions consulted by late spans.
	NonSampledCacheSize int
	// Clock injects time. Defaults to a SystemClock.
	Clock Clock
	// Sink receives retained traces/late spans. Defaults to a no-op sink.
	Sink Sink
}

// Stats is a point-in-time snapshot of processor counters and cache sizes.
type Stats struct {
	Pending              int
	SampledCacheLen      int
	NonSampledCacheLen   int
	DecidedTraces        int64
	EvictedPendingTraces int64
	LateSpansSampled     int64
	LateSpansDropped     int64
}

// Processor is a dependency-free tail sampling engine.
//
// All exported methods are safe for concurrent use. Decisions only advance
// through AddSpan, Tick and Flush, so tests need no time.Sleep.
type Processor struct {
	mu sync.Mutex

	clock        Clock
	sink         Sink
	policies     []Policy
	decisionWait time.Duration

	pending          *lru[TraceID, *Trace]
	sampledCache     *lru[TraceID, Decision]
	nonSampledCache  *lru[TraceID, Decision]
	decided          int64
	evictedPending   int64
	lateSpansSampled int64
	lateSpansDropped int64
}

// NewProcessor validates config and builds a ready-to-use processor.
func NewProcessor(config Config) (*Processor, error) {
	if len(config.Policies) == 0 {
		return nil, errEmptyPolicies
	}
	for _, policy := range config.Policies {
		if policy == nil {
			return nil, errNilPolicy
		}
	}
	if config.DecisionWait <= 0 {
		return nil, fmt.Errorf("%w: decision_wait must be positive", errInvalidConfig)
	}

	clock := config.Clock
	if clock == nil {
		clock = SystemClock{}
	}
	sink := config.Sink
	if sink == nil {
		sink = noopSink{}
	}

	numTraces := config.NumTraces
	if numTraces <= 0 {
		numTraces = 50000
	}
	sampledCacheSize := config.SampledCacheSize
	if sampledCacheSize <= 0 {
		sampledCacheSize = 1000
	}
	nonSampledCacheSize := config.NonSampledCacheSize
	if nonSampledCacheSize <= 0 {
		nonSampledCacheSize = 1000
	}

	return &Processor{
		clock:           clock,
		sink:            sink,
		policies:        append([]Policy(nil), config.Policies...),
		decisionWait:    config.DecisionWait,
		pending:         newLRU[TraceID, *Trace](numTraces),
		sampledCache:    newLRU[TraceID, Decision](sampledCacheSize),
		nonSampledCache: newLRU[TraceID, Decision](nonSampledCacheSize),
	}, nil
}

// AddSpan buffers a span, handles a late span via the decision caches, or
// triggers an immediate LRU decision when the pending pool is full.
func (p *Processor) AddSpan(span *Span) error {
	if span == nil {
		return fmt.Errorf("%w: nil span", errInvalidConfig)
	}
	if !span.TraceID.IsValid() {
		return errInvalidTraceID
	}

	p.mu.Lock()
	defer p.mu.Unlock()

	now := p.clock.Now()
	if decision, ok := p.lookupDecision(span.TraceID); ok {
		if decision.Sampled() {
			p.lateSpansSampled++
			p.sink.ConsumeLateSpan(span, decision)
		} else {
			p.lateSpansDropped++
		}
		return nil
	}

	if trace, ok := p.pending.Get(span.TraceID); ok {
		trace.add(span, now)
		return nil
	}

	trace := newTrace(span.TraceID, span, now)
	var victim *Trace
	if p.pending.Len() >= p.pending.capacity {
		if _, oldest, ok := p.pending.Oldest(); ok {
			victim = oldest
		}
	}
	_, _, evicted := p.pending.Put(span.TraceID, trace)
	if evicted && victim != nil {
		// The pool is full: decide the oldest pending trace immediately on
		// the spans available instead of silently dropping it.
		p.evictedPending++
		p.finalize(victim)
	}
	return nil
}

// Tick decides every trace whose waiting window has elapsed. Due traces are
// processed in a deterministic (lastSeen, traceID) order for reproducibility.
func (p *Processor) Tick() int {
	p.mu.Lock()
	defer p.mu.Unlock()

	now := p.clock.Now()
	due := make([]*Trace, 0)
	for _, trace := range p.pending.Values() {
		if now.Sub(trace.lastSeen) >= p.decisionWait {
			due = append(due, trace)
		}
	}
	sort.Slice(due, func(i, j int) bool {
		if due[i].lastSeen.Equal(due[j].lastSeen) {
			return due[i].ID.String() < due[j].ID.String()
		}
		return due[i].lastSeen.Before(due[j].lastSeen)
	})

	for _, trace := range due {
		p.finalize(trace)
	}
	return len(due)
}

// Flush forces an immediate decision for all pending traces.
func (p *Processor) Flush() int {
	p.mu.Lock()
	defer p.mu.Unlock()

	traces := p.pending.Values()
	sort.Slice(traces, func(i, j int) bool {
		if traces[i].lastSeen.Equal(traces[j].lastSeen) {
			return traces[i].ID.String() < traces[j].ID.String()
		}
		return traces[i].lastSeen.Before(traces[j].lastSeen)
	})
	for _, trace := range traces {
		p.finalize(trace)
	}
	return len(traces)
}

// Stats returns a consistent snapshot of internal counters.
func (p *Processor) Stats() Stats {
	p.mu.Lock()
	defer p.mu.Unlock()
	return Stats{
		Pending:              p.pending.Len(),
		SampledCacheLen:      p.sampledCache.Len(),
		NonSampledCacheLen:   p.nonSampledCache.Len(),
		DecidedTraces:        p.decided,
		EvictedPendingTraces: p.evictedPending,
		LateSpansSampled:     p.lateSpansSampled,
		LateSpansDropped:     p.lateSpansDropped,
	}
}

// PendingTrace returns a copy-backed snapshot for tests and diagnostics.
func (p *Processor) PendingTrace(id TraceID) (*Trace, bool) {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.pending.Peek(id)
}

// lookupDecision checks both decision caches and refreshes recency on hits.
func (p *Processor) lookupDecision(id TraceID) (Decision, bool) {
	if decision, ok := p.sampledCache.Get(id); ok {
		return decision, true
	}
	if decision, ok := p.nonSampledCache.Get(id); ok {
		return decision, true
	}
	return NotSampled, false
}

// decideTrace evaluates all policies without short-circuiting, then applies
// InvertNotSampled > Sampled > InvertSampled > NotSampled.
func (p *Processor) decideTrace(trace *Trace) Decision {
	ctx := EvalContext{Now: p.clock.Now()}
	verdicts := make([]Decision, 0, len(p.policies))
	for _, policy := range p.policies {
		verdicts = append(verdicts, policy.Evaluate(ctx, trace))
	}
	return combine(verdicts...)
}

// finalize removes a pending trace, records its decision and routes retained
// spans to the sink. The caller must hold p.mu.
func (p *Processor) finalize(trace *Trace) {
	decision := p.decideTrace(trace)
	p.pending.Delete(trace.ID)
	p.decided++

	if decision.Sampled() {
		p.sampledCache.Put(trace.ID, decision)
		p.sink.ConsumeTrace(trace, decision)
		return
	}
	p.nonSampledCache.Put(trace.ID, decision)
}
