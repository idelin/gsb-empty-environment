package tailsampling

import (
	"container/list"
	"context"
	"sync"
	"time"
)

// Outcome describes what Ingest did with a span.
type Outcome int

const (
	// OutcomeBuffered means the span was appended to a pending trace that has
	// not reached its decision yet.
	OutcomeBuffered Outcome = iota
	// OutcomeLateKept means the span belonged to a trace with a cached keep
	// decision and was forwarded to the sink immediately.
	OutcomeLateKept
	// OutcomeLateDropped means the span belonged to a trace with a cached drop
	// decision and was discarded.
	OutcomeLateDropped
	// OutcomeClosed means the engine has been closed and the span was rejected.
	OutcomeClosed
)

// IngestResult is the per-span result of Engine.Ingest.
type IngestResult struct {
	// Outcome is the handling applied to the submitted span.
	Outcome Outcome
	// TraceID is the span's TraceID.
	TraceID string
	// EarlyDecisions lists verdicts forced by memory-pressure eviction while
	// processing this call, in earliest-arrival order. Usually empty.
	EarlyDecisions []Decision
}

// Sink receives finalized decisions and retained spans. Sink implementations
// must be safe for concurrent use because Ingest callers may run in parallel.
type Sink interface {
	OnDecision(decision Decision)
	OnSpan(span *Span)
}

// FuncSink adapts plain functions to the Sink interface. A nil function field
// is simply skipped.
type FuncSink struct {
	OnDecisionFn func(Decision)
	OnSpanFn     func(*Span)
}

// OnDecision implements Sink.
func (s FuncSink) OnDecision(decision Decision) {
	if s.OnDecisionFn != nil {
		s.OnDecisionFn(decision)
	}
}

// OnSpan implements Sink.
func (s FuncSink) OnSpan(span *Span) {
	if s.OnSpanFn != nil {
		s.OnSpanFn(span)
	}
}

// NopSink discards all events.
type NopSink struct{}

// OnDecision implements Sink.
func (NopSink) OnDecision(Decision) {}

// OnSpan implements Sink.
func (NopSink) OnSpan(*Span) {}

// Recorder is a concurrency-safe in-memory Sink used by tests, examples and
// small gateways that want to inspect output directly.
type Recorder struct {
	mu           sync.Mutex
	decisions    []Decision
	spans        []*Span
	decisionsBy  map[string]Decision
	spansByTrace map[string][]*Span
}

// NewRecorder creates an empty Recorder.
func NewRecorder() *Recorder {
	return &Recorder{
		decisionsBy:  make(map[string]Decision),
		spansByTrace: make(map[string][]*Span),
	}
}

// OnDecision records a verdict.
func (r *Recorder) OnDecision(decision Decision) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.decisions = append(r.decisions, decision)
	r.decisionsBy[decision.TraceID] = decision
}

// OnSpan records a retained span.
func (r *Recorder) OnSpan(span *Span) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.spans = append(r.spans, span)
	r.spansByTrace[span.TraceID] = append(r.spansByTrace[span.TraceID], span)
}

// Decisions returns a copy of all recorded decisions in emission order.
func (r *Recorder) Decisions() []Decision {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]Decision, len(r.decisions))
	copy(out, r.decisions)
	return out
}

// Spans returns a copy of all recorded spans in emission order.
func (r *Recorder) Spans() []*Span {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]*Span, len(r.spans))
	copy(out, r.spans)
	return out
}

// DecisionFor returns the latest recorded decision for a TraceID.
func (r *Recorder) DecisionFor(traceID string) (Decision, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	d, ok := r.decisionsBy[traceID]
	return d, ok
}

// SpansFor returns a copy of all recorded spans for a TraceID.
func (r *Recorder) SpansFor(traceID string) []*Span {
	r.mu.Lock()
	defer r.mu.Unlock()
	in := r.spansByTrace[traceID]
	out := make([]*Span, len(in))
	copy(out, in)
	return out
}

// DecisionCount returns the number of recorded decisions.
func (r *Recorder) DecisionCount() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.decisions)
}

// SpanCount returns the number of recorded spans.
func (r *Recorder) SpanCount() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.spans)
}

// EngineStats is a point-in-time snapshot of engine accounting.
type EngineStats struct {
	SpansReceived      int64
	SpansBuffered      int64
	TracesStarted      int64
	TracesDecided      int64
	TracesKept         int64
	TracesDropped      int64
	EarlyEvictions     int64
	LateSpansForwarded int64
	LateSpansDiscarded int64
	RateLimited        int64
	ActiveTraces       int64
	ActiveBytes        int64
}

type emissionKind int

const (
	emissionDecision emissionKind = iota
	emissionSpan
)

type emission struct {
	kind     emissionKind
	decision Decision
	span     *Span
}

// traceState is one pending (not yet decided) trace. The order list element
// keeps the earliest-arrival queue for memory eviction.
type traceState struct {
	id        string
	spans     []*Span
	firstSeen time.Time
	bytes     int64
	elem      *list.Element
}

// Engine is the tail-based sampling engine. All mutable state is guarded by mu;
// sink callbacks are always invoked outside mu so a slow downstream cannot block
// ingestion or deadlock against engine calls from the sink.
type Engine struct {
	cfg     Config
	clock   Clock
	cache   *DecisionCache
	limiter *TokenBucket
	sink    Sink

	mu          sync.Mutex
	traces      map[string]*traceState
	order       *list.List
	activeBytes int64
	closed      bool
	closeOnce   sync.Once
	closeCh     chan struct{}
	stats       EngineStats
}

// NewEngine validates cfg, applies zero-value defaults and constructs an
// engine. It returns ErrInvalidConfig-wrapped errors for bad settings.
func NewEngine(cfg Config) (*Engine, error) {
	cfg.applyDefaults()
	if err := cfg.validate(); err != nil {
		return nil, err
	}
	clock := cfg.Clock
	if clock == nil {
		clock = RealClock{}
	}
	sink := cfg.Sink
	if sink == nil {
		sink = NopSink{}
	}
	engine := &Engine{
		cfg:     cfg,
		clock:   clock,
		sink:    sink,
		cache:   NewDecisionCache(cfg.DecisionCacheSize, cfg.DecisionCacheTTL, clock),
		traces:  make(map[string]*traceState),
		order:   list.New(),
		closeCh: make(chan struct{}),
	}
	if cfg.RateLimit.TracesPerSecond > 0 {
		engine.limiter = NewTokenBucket(cfg.RateLimit.TracesPerSecond, cfg.RateLimit.Burst, clock)
	}
	return engine, nil
}

// Config returns the normalized configuration in use.
func (e *Engine) Config() Config { return e.cfg }

// RateLimiter returns the global quota bucket, or nil when rate limiting is
// disabled.
func (e *Engine) RateLimiter() *TokenBucket { return e.limiter }

// CacheStats returns decision-cache accounting.
func (e *Engine) CacheStats() CacheStats { return e.cache.Stats() }

// DecisionFor returns the cached final decision for a TraceID. It is the same
// lookup used by late-span handling.
func (e *Engine) DecisionFor(traceID string) (Decision, bool) {
	return e.cache.Get(traceID)
}

// Stats returns a consistent snapshot of engine counters and active memory.
func (e *Engine) Stats() EngineStats {
	e.mu.Lock()
	defer e.mu.Unlock()
	snapshot := e.stats
	snapshot.ActiveTraces = int64(e.order.Len())
	snapshot.ActiveBytes = e.activeBytes
	return snapshot
}

// Ingest accepts one span from the unordered stream.
//
// A span for a TraceID with a cached decision is handled by the decision
// cache (forwarded or discarded) and never re-aggregated. Otherwise it is
// appended to the pending trace. If active memory crosses MaxMemoryBytes, the
// oldest pending traces are finalized immediately in arrival order.
func (e *Engine) Ingest(in Span) IngestResult {
	e.mu.Lock()
	if e.closed {
		e.mu.Unlock()
		return IngestResult{Outcome: OutcomeClosed, TraceID: in.TraceID}
	}
	e.stats.SpansReceived++
	now := e.clock.Now()
	traceID := in.TraceID

	// Fast path: a final decision already exists for this TraceID.
	if decision, ok := e.cache.Get(traceID); ok {
		if decision.Sampled {
			e.stats.LateSpansForwarded++
			span := cloneSpan(in)
			e.mu.Unlock()
			e.sink.OnSpan(span)
			return IngestResult{Outcome: OutcomeLateKept, TraceID: traceID}
		}
		e.stats.LateSpansDiscarded++
		e.mu.Unlock()
		return IngestResult{Outcome: OutcomeLateDropped, TraceID: traceID}
	}

	trace := e.traces[traceID]
	var emissions []emission
	var earlyDecisions []Decision
	if trace == nil {
		trace = &traceState{
			id:        traceID,
			firstSeen: now,
			bytes:     traceOverheadBytes,
		}
		trace.elem = e.order.PushBack(trace)
		e.traces[traceID] = trace
		e.activeBytes += traceOverheadBytes
		e.stats.TracesStarted++
	}

	span := cloneSpan(in)
	spanBytes := SpanByteSize(span)
	trace.spans = append(trace.spans, span)
	trace.bytes += spanBytes
	e.activeBytes += spanBytes
	e.stats.SpansBuffered++

	if e.activeBytes > e.cfg.MaxMemoryBytes {
		earlyDecisions = e.evictUnderPressureLocked(now, &emissions)
	}

	e.mu.Unlock()
	e.dispatch(emissions)
	return IngestResult{
		Outcome:        OutcomeBuffered,
		TraceID:        traceID,
		EarlyDecisions: earlyDecisions,
	}
}

// ProcessDue runs one decision scan at time now: every pending trace whose
// first-seen plus DecisionWait is not after now is finalized in FIFO arrival
// order, and expired cache entries are purged. It returns the number of
// traces decided. This is the deterministic entry point for virtual-clock
// tests; Run calls it periodically with the configured clock.
func (e *Engine) ProcessDue(now time.Time) int {
	e.mu.Lock()
	if e.closed {
		e.mu.Unlock()
		return 0
	}

	var due []*traceState
	for elem := e.order.Front(); elem != nil; elem = elem.Next() {
		trace := elem.Value.(*traceState)
		deadline := trace.firstSeen.Add(e.cfg.DecisionWait)
		if !deadline.After(now) {
			due = append(due, trace)
		}
	}

	var emissions []emission
	for _, trace := range due {
		if current, ok := e.traces[trace.id]; !ok || current != trace {
			continue
		}
		e.finalizeLocked(trace, now, TriggerDecisionWait, false, &emissions)
	}
	e.cache.PurgeExpired(now)
	e.mu.Unlock()

	e.dispatch(emissions)
	return len(due)
}

// Run drives ProcessDue on a ScanInterval ticker until ctx is canceled or
// Close is called. It is intended to be started in a goroutine.
func (e *Engine) Run(ctx context.Context) error {
	interval := e.cfg.ScanInterval
	if interval <= 0 {
		interval = defaultScanInterval
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-e.closeCh:
			return nil
		case <-ticker.C:
			e.ProcessDue(e.clock.Now())
		}
	}
}

// Close marks the engine closed and unblocks Run. It is idempotent. Ingest
// after Close returns OutcomeClosed.
func (e *Engine) Close() error {
	e.closeOnce.Do(func() {
		e.mu.Lock()
		e.closed = true
		e.mu.Unlock()
		close(e.closeCh)
	})
	return nil
}

// evictUnderPressureLocked finalizes oldest pending traces until active memory
// is at or below MaxMemoryBytes or no pending trace remains. The caller holds
// e.mu. Verdicts are appended to emissions and returned in eviction order.
func (e *Engine) evictUnderPressureLocked(now time.Time, emissions *[]emission) []Decision {
	var evicted []Decision
	for e.activeBytes > e.cfg.MaxMemoryBytes && e.order.Len() > 0 {
		front := e.order.Front()
		trace, ok := front.Value.(*traceState)
		if !ok {
			e.order.Remove(front)
			continue
		}
		decision := e.finalizeLocked(trace, now, TriggerMemoryPressure, true, emissions)
		evicted = append(evicted, decision)
		e.stats.EarlyEvictions++
	}
	return evicted
}

// finalizeLocked evaluates and publishes one trace verdict. The trace is
// removed from the pending map/queue and its bytes released exactly once; the
// verdict is stored in the decision cache and its emissions are queued. The
// caller holds e.mu.
func (e *Engine) finalizeLocked(trace *traceState, now time.Time, trigger string, early bool, emissions *[]emission) Decision {
	delete(e.traces, trace.id)
	e.order.Remove(trace.elem)
	e.activeBytes -= trace.bytes
	if e.activeBytes < 0 {
		e.activeBytes = 0
	}

	decision := evaluateDecision(&e.cfg, e.limiter, now, trace)
	decision.Trigger = trigger
	decision.Early = early
	e.cache.Put(decision)

	e.stats.TracesDecided++
	if decision.Sampled {
		e.stats.TracesKept++
	} else {
		e.stats.TracesDropped++
	}
	if decision.Reason == ReasonRateLimited {
		e.stats.RateLimited++
	}

	*emissions = append(*emissions, emission{kind: emissionDecision, decision: decision})
	if decision.Sampled {
		for _, span := range trace.spans {
			*emissions = append(*emissions, emission{kind: emissionSpan, span: span})
		}
	}
	return decision
}

func (e *Engine) dispatch(emissions []emission) {
	for _, item := range emissions {
		switch item.kind {
		case emissionDecision:
			e.sink.OnDecision(item.decision)
		case emissionSpan:
			e.sink.OnSpan(item.span)
		}
	}
}
