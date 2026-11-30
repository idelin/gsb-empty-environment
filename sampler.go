package tailsampling

import (
	"container/heap"
	"fmt"
	"hash/fnv"
	"math"
	"regexp"
	"sort"
	"strings"
	"sync"
	"time"
)

// LatencyMode selects the duration used by LatencyThreshold.
type LatencyMode int

const (
	// LatencyTraceSpan uses the corrected whole-trace end-to-end span.
	LatencyTraceSpan LatencyMode = iota
	// LatencyRootSpan uses the corrected representative root-span duration.
	LatencyRootSpan
)

// AttributeMatchMode selects how StringAttributePolicy compares values.
type AttributeMatchMode int

const (
	MatchExact AttributeMatchMode = iota
	MatchPrefix
	MatchContains
	MatchRegexp
)

// StringAttributePolicy samples a trace when any span has a matching string
// attribute. The zero Match mode is MatchExact.
type StringAttributePolicy struct {
	Key   string
	Value string
	Match AttributeMatchMode
}

// RateLimitConfig is a token bucket measured in spans per second. A trace that
// matches a high-priority policy consumes one token per span in the trace.
type RateLimitConfig struct {
	SpansPerSecond float64
	Burst          int
}

// ProbabilisticConfig is a deterministic fallback based on the trace-id. A
// Percentage of 100 samples every trace and 0 samples none.
type ProbabilisticConfig struct {
	Percentage float64
}

// Config configures an Engine.
type Config struct {
	// DecisionWait is the maximum time between a trace's first observed span
	// and its normal decision. Zero means decide at the next engine tick.
	DecisionWait time.Duration

	// MaxTraces is a hard cap on active, not-yet-decided traces.
	MaxTraces int

	// MaxDecisionCache is a hard cap on decided trace-ids retained for
	// late-arriving spans. Zero defaults to MaxTraces.
	MaxDecisionCache int

	AlwaysSampleOnError bool

	// LatencyThreshold is enabled when positive.
	LatencyThreshold time.Duration
	LatencyMode      LatencyMode

	StringAttributes []StringAttributePolicy
	RateLimit        *RateLimitConfig
	Probabilistic    *ProbabilisticConfig

	// Now is injectable for deterministic tests. Nil uses time.Now.
	Now func() time.Time
}

// DefaultConfig returns a conservative baseline configuration.
func DefaultConfig() Config {
	return Config{
		DecisionWait:     30 * time.Second,
		MaxTraces:        10_000,
		MaxDecisionCache: 10_000,
		LatencyMode:      LatencyTraceSpan,
		Probabilistic:    &ProbabilisticConfig{Percentage: 0},
	}
}

// Decision is an immutable sampling decision for one trace-id.
type Decision struct {
	TraceID     string
	Sampled     bool
	Reason      string
	Policy      string
	DecidedAt   time.Time
	Early       bool
	RateLimited bool
	SpanCount   int
}

// Decision reason and policy identifiers.
const (
	ReasonError             = "error"
	ReasonLatency           = "latency_threshold"
	ReasonAttribute         = "string_attribute"
	ReasonRateLimited       = "rate_limited"
	ReasonProbabilistic     = "probabilistic"
	ReasonProbabilisticDrop = "probabilistic_drop"
	ReasonNoPolicyMatch     = "no_policy_match"

	PolicyAlwaysSampleOnError = "always_sample_on_error"
	PolicyLatencyThreshold    = "latency_threshold"
	PolicyStringAttribute     = "string_attribute"
	PolicyCompositeRateLimit  = "composite_rate_limit"
	PolicyProbabilistic       = "probabilistic"
)

// AddResult reports what happened while ingesting a span.
type AddResult struct {
	TraceID  string
	Decided  bool
	Late     bool
	Decision Decision
	Expired  []Decision
	Evicted  []Decision
}

// Stats is a snapshot of engine counters.
type Stats struct {
	ActiveTraces    int
	CachedDecisions int
	TotalSpans      int64
	LateSpans       int64
	DecisionCount   int64
	ExpiredTraces   int64
	EvictedTraces   int64
}

type activeTrace struct {
	trace     *Trace
	firstSeen time.Time
	lastSeen  time.Time
	seq       int64
}

type decisionEntry struct {
	decision  Decision
	lateSpans int
	seq       int64
}

type traceHeap []traceHeapItem

type traceHeapItem struct {
	seq     int64
	traceID string
	at      time.Time
}

func (h traceHeap) Len() int { return len(h) }
func (h traceHeap) Less(i, j int) bool {
	if !h[i].at.Equal(h[j].at) {
		return h[i].at.Before(h[j].at)
	}
	return h[i].seq < h[j].seq
}
func (h traceHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }
func (h *traceHeap) Push(x any)   { *h = append(*h, x.(traceHeapItem)) }
func (h *traceHeap) Pop() any {
	old := *h
	n := len(old)
	item := old[n-1]
	*h = old[:n-1]
	return item
}

type attributeMatcher struct {
	key   string
	value string
	mode  AttributeMatchMode
	re    *regexp.Regexp
}

// Engine is a stateful, concurrency-safe tail-sampling engine.
type Engine struct {
	mutex sync.Mutex
	cfg   Config

	active     map[string]*activeTrace
	activeHeap traceHeap

	decisions    map[string]*decisionEntry
	decisionHeap traceHeap

	sequence int64
	bucket   *tokenBucket
	matchers []attributeMatcher
	now      func() time.Time
	stats    Stats
}

// NewEngine validates a configuration and constructs an engine.
func NewEngine(cfg Config) (*Engine, error) {
	if cfg.DecisionWait < 0 {
		return nil, fmt.Errorf("DecisionWait must not be negative")
	}
	if cfg.MaxTraces <= 0 {
		return nil, fmt.Errorf("MaxTraces must be positive")
	}
	if cfg.MaxDecisionCache == 0 {
		cfg.MaxDecisionCache = cfg.MaxTraces
	}
	if cfg.MaxDecisionCache < 0 {
		return nil, fmt.Errorf("MaxDecisionCache must not be negative")
	}
	if cfg.LatencyThreshold < 0 {
		return nil, fmt.Errorf("LatencyThreshold must not be negative")
	}
	if cfg.Probabilistic != nil {
		if cfg.Probabilistic.Percentage < 0 || cfg.Probabilistic.Percentage > 100 {
			return nil, fmt.Errorf("Probabilistic.Percentage must be between 0 and 100")
		}
	}
	cfg.StringAttributes = append([]StringAttributePolicy(nil), cfg.StringAttributes...)
	if cfg.RateLimit != nil {
		rateLimit := *cfg.RateLimit
		cfg.RateLimit = &rateLimit
	}
	if cfg.Probabilistic != nil {
		probabilistic := *cfg.Probabilistic
		cfg.Probabilistic = &probabilistic
	}

	matchers := make([]attributeMatcher, 0, len(cfg.StringAttributes))
	for _, policy := range cfg.StringAttributes {
		if policy.Key == "" {
			return nil, fmt.Errorf("StringAttributePolicy key must not be empty")
		}
		matcher := attributeMatcher{key: policy.Key, value: policy.Value, mode: policy.Match}
		if policy.Match == MatchRegexp {
			compiled, err := regexp.Compile(policy.Value)
			if err != nil {
				return nil, fmt.Errorf("StringAttributePolicy %q regexp: %w", policy.Key, err)
			}
			matcher.re = compiled
		}
		matchers = append(matchers, matcher)
	}

	var bucket *tokenBucket
	if cfg.RateLimit != nil {
		rate := cfg.RateLimit.SpansPerSecond
		if rate <= 0 {
			return nil, fmt.Errorf("RateLimit.SpansPerSecond must be positive")
		}
		burst := cfg.RateLimit.Burst
		if burst == 0 {
			burst = int(math.Ceil(rate))
			if burst < 1 {
				burst = 1
			}
		}
		if burst < 0 {
			return nil, fmt.Errorf("RateLimit.Burst must not be negative")
		}
		bucket = &tokenBucket{rate: rate, capacity: float64(burst), tokens: float64(burst)}
	}

	now := cfg.Now
	if now == nil {
		now = time.Now
	}

	return &Engine{
		cfg:       cfg,
		active:    make(map[string]*activeTrace),
		decisions: make(map[string]*decisionEntry),
		bucket:    bucket,
		matchers:  matchers,
		now:       now,
	}, nil
}

// AddSpan ingests a span using the engine clock.
func (e *Engine) AddSpan(span Span) (AddResult, error) {
	return e.AddSpanAt(span, e.now())
}

// AddSpanAt ingests a span at an explicit time. Expired decision windows are
// finalized before the span is attached, so a span arriving after its trace's
// window automatically inherits the cached decision.
func (e *Engine) AddSpanAt(span Span, now time.Time) (AddResult, error) {
	e.mutex.Lock()
	defer e.mutex.Unlock()

	if span.TraceID == "" {
		return AddResult{}, fmt.Errorf("span trace-id must not be empty")
	}
	if strings.TrimSpace(span.SpanID) == "" {
		return AddResult{}, fmt.Errorf("span-id must not be empty")
	}
	e.stats.TotalSpans++
	result := AddResult{TraceID: span.TraceID}
	result.Expired = e.expireLocked(now)

	if entry, ok := e.decisions[span.TraceID]; ok {
		entry.lateSpans++
		e.stats.LateSpans++
		result.Decided = true
		result.Late = true
		result.Decision = entry.decision
		e.maybeCompactActiveHeapLocked()
		return result, nil
	}

	active := e.active[span.TraceID]
	if active == nil {
		for len(e.active) >= e.cfg.MaxTraces {
			evicted, ok := e.evictOldestActiveLocked(now)
			if !ok {
				break
			}
			result.Evicted = append(result.Evicted, evicted)
		}
		active = &activeTrace{
			trace:     NewTrace(span.TraceID),
			firstSeen: now,
			lastSeen:  now,
			seq:       e.nextSequence(),
		}
		e.active[span.TraceID] = active
		heap.Push(&e.activeHeap, traceHeapItem{seq: active.seq, traceID: span.TraceID, at: active.firstSeen})
	}

	if err := active.trace.AddSpan(span); err != nil {
		return result, err
	}
	active.lastSeen = now
	e.maybeCompactActiveHeapLocked()
	return result, nil
}

// Tick expires decision windows at the supplied time.
func (e *Engine) Tick(now time.Time) []Decision {
	e.mutex.Lock()
	defer e.mutex.Unlock()
	out := e.expireLocked(now)
	e.maybeCompactActiveHeapLocked()
	return out
}

// Flush finalizes all active traces, marking a trace Early when its
// decision_wait window has not elapsed yet.
func (e *Engine) Flush(now time.Time) []Decision {
	e.mutex.Lock()
	defer e.mutex.Unlock()

	states := make([]*activeTrace, 0, len(e.active))
	for _, state := range e.active {
		states = append(states, state)
	}
	sortActiveStates(states)
	out := make([]Decision, 0, len(states))
	for _, state := range states {
		early := !now.Before(state.firstSeen.Add(e.cfg.DecisionWait))
		decision := e.finalizeLocked(state, now, early)
		out = append(out, decision)
	}
	e.maybeCompactActiveHeapLocked()
	return out
}

// Close finalizes all active traces using the engine clock.
func (e *Engine) Close() []Decision {
	return e.Flush(e.now())
}

// DecideTrace forces a decision for an active trace. If the trace already has a
// cached decision, that original decision is returned to preserve consistency.
func (e *Engine) DecideTrace(traceID string, now time.Time) (Decision, bool) {
	e.mutex.Lock()
	defer e.mutex.Unlock()

	if entry, ok := e.decisions[traceID]; ok {
		return entry.decision, true
	}
	state, ok := e.active[traceID]
	if !ok {
		return Decision{}, false
	}
	early := now.Before(state.firstSeen.Add(e.cfg.DecisionWait))
	decision := e.finalizeLocked(state, now, early)
	e.maybeCompactActiveHeapLocked()
	return decision, true
}

// DecisionFor returns the cached decision for a trace-id.
func (e *Engine) DecisionFor(traceID string) (Decision, bool) {
	e.mutex.Lock()
	defer e.mutex.Unlock()
	entry, ok := e.decisions[traceID]
	if !ok {
		return Decision{}, false
	}
	return entry.decision, true
}

// LateSpanCount returns how many late spans inherited this trace's cached
// decision.
func (e *Engine) LateSpanCount(traceID string) (int, bool) {
	e.mutex.Lock()
	defer e.mutex.Unlock()
	entry, ok := e.decisions[traceID]
	if !ok {
		return 0, false
	}
	return entry.lateSpans, true
}

// ActiveTrace returns the live, undecided trace for inspection.
func (e *Engine) ActiveTrace(traceID string) (*Trace, bool) {
	e.mutex.Lock()
	defer e.mutex.Unlock()
	state, ok := e.active[traceID]
	if !ok {
		return nil, false
	}
	return state.trace, true
}

// Stats returns a counter snapshot.
func (e *Engine) Stats() Stats {
	e.mutex.Lock()
	defer e.mutex.Unlock()
	out := e.stats
	out.ActiveTraces = len(e.active)
	out.CachedDecisions = len(e.decisions)
	return out
}

func (e *Engine) expireLocked(now time.Time) []Decision {
	if len(e.active) == 0 {
		e.maybeCompactActiveHeapLocked()
		return nil
	}
	var expired []*activeTrace
	for _, state := range e.active {
		deadline := state.firstSeen.Add(e.cfg.DecisionWait)
		if !now.Before(deadline) {
			expired = append(expired, state)
		}
	}
	if len(expired) == 0 {
		return nil
	}
	sortActiveStates(expired)
	out := make([]Decision, 0, len(expired))
	for _, state := range expired {
		out = append(out, e.finalizeLocked(state, now, false))
	}
	e.maybeCompactActiveHeapLocked()
	return out
}

func (e *Engine) evictOldestActiveLocked(now time.Time) (Decision, bool) {
	for e.activeHeap.Len() > 0 {
		item := heap.Pop(&e.activeHeap).(traceHeapItem)
		state, ok := e.active[item.traceID]
		if !ok || state.seq != item.seq || !state.firstSeen.Equal(item.at) {
			continue
		}
		e.stats.EvictedTraces++
		return e.finalizeLocked(state, now, true), true
	}
	// Fallback for defensive consistency if the heap was damaged.
	var oldest *activeTrace
	for _, state := range e.active {
		if oldest == nil ||
			state.firstSeen.Before(oldest.firstSeen) ||
			(state.firstSeen.Equal(oldest.firstSeen) && state.seq < oldest.seq) {
			oldest = state
		}
	}
	if oldest == nil {
		return Decision{}, false
	}
	e.stats.EvictedTraces++
	return e.finalizeLocked(oldest, now, true), true
}

func (e *Engine) finalizeLocked(state *activeTrace, now time.Time, early bool) Decision {
	decision := e.decideLocked(state.trace, now, early)
	delete(e.active, state.trace.TraceID)
	e.storeDecisionLocked(decision)
	e.stats.DecisionCount++
	return decision
}

func (e *Engine) storeDecisionLocked(decision Decision) {
	if _, exists := e.decisions[decision.TraceID]; exists {
		return
	}
	for len(e.decisions) >= e.cfg.MaxDecisionCache && e.decisionHeap.Len() > 0 {
		item := heap.Pop(&e.decisionHeap).(traceHeapItem)
		if _, ok := e.decisions[item.traceID]; ok {
			delete(e.decisions, item.traceID)
		}
	}
	entry := &decisionEntry{
		decision: decision,
		seq:      e.nextSequence(),
	}
	e.decisions[decision.TraceID] = entry
	heap.Push(&e.decisionHeap, traceHeapItem{seq: entry.seq, traceID: decision.TraceID, at: decision.DecidedAt})
}

func (e *Engine) decideLocked(trace *Trace, now time.Time, early bool) Decision {
	spanCount := trace.SpanCount()
	base := Decision{
		TraceID:   trace.TraceID,
		DecidedAt: now,
		Early:     early,
		SpanCount: spanCount,
	}

	// Highest priority: errors are kept even when a composite quota is
	// exhausted. This is the strongest, non-probabilistic guarantee.
	if e.cfg.AlwaysSampleOnError && trace.HasError() {
		base.Sampled = true
		base.Reason = ReasonError
		base.Policy = PolicyAlwaysSampleOnError
		return base
	}

	candidateReason, candidatePolicy := "", ""
	if e.cfg.LatencyThreshold > 0 {
		var duration int64
		var ok bool
		if e.cfg.LatencyMode == LatencyRootSpan {
			duration, ok = trace.RootDuration()
		} else {
			duration = trace.EndToEndDuration()
			ok = true
		}
		if ok && duration >= int64(e.cfg.LatencyThreshold) {
			candidateReason, candidatePolicy = ReasonLatency, PolicyLatencyThreshold
		}
	}

	if candidateReason == "" && len(e.matchers) > 0 {
		if e.traceMatchesAttributes(trace) {
			candidateReason, candidatePolicy = ReasonAttribute, PolicyStringAttribute
		}
	}

	if candidateReason != "" {
		if e.bucket == nil || e.bucket.allow(spanCount, now) {
			base.Sampled = true
			base.Reason = candidateReason
			base.Policy = candidatePolicy
			return base
		}
		base.RateLimited = true
	}

	if e.cfg.Probabilistic != nil && deterministicSample(trace.TraceID, e.cfg.Probabilistic.Percentage) {
		base.Sampled = true
		base.Reason = ReasonProbabilistic
		base.Policy = PolicyProbabilistic
		return base
	}

	probabilisticConfigured := e.cfg.Probabilistic != nil
	if base.RateLimited {
		base.Reason = ReasonRateLimited
		base.Policy = PolicyCompositeRateLimit
	} else if probabilisticConfigured {
		base.Reason = ReasonProbabilisticDrop
		base.Policy = PolicyProbabilistic
	} else if candidateReason == "" {
		base.Reason = ReasonNoPolicyMatch
		base.Policy = ""
	} else {
		base.Reason = ReasonProbabilisticDrop
		base.Policy = PolicyProbabilistic
	}
	return base
}

func (e *Engine) traceMatchesAttributes(trace *Trace) bool {
	for _, span := range trace.Spans() {
		for _, matcher := range e.matchers {
			value, ok := span.Attributes[matcher.key]
			if !ok {
				continue
			}
			switch matcher.mode {
			case MatchExact:
				if value == matcher.value {
					return true
				}
			case MatchPrefix:
				if strings.HasPrefix(value, matcher.value) {
					return true
				}
			case MatchContains:
				if strings.Contains(value, matcher.value) {
					return true
				}
			case MatchRegexp:
				if matcher.re != nil && matcher.re.MatchString(value) {
					return true
				}
			}
		}
	}
	return false
}

func (e *Engine) nextSequence() int64 {
	e.sequence++
	return e.sequence
}

func (e *Engine) maybeCompactActiveHeapLocked() {
	if len(e.activeHeap) <= len(e.active)*2+64 {
		return
	}
	rebuilt := make(traceHeap, 0, len(e.active))
	for traceID, state := range e.active {
		rebuilt = append(rebuilt, traceHeapItem{
			seq:     state.seq,
			traceID: traceID,
			at:      state.firstSeen,
		})
	}
	heap.Init(&rebuilt)
	e.activeHeap = rebuilt
}

func sortActiveStates(states []*activeTrace) {
	sort.Slice(states, func(i, j int) bool {
		if !states[i].firstSeen.Equal(states[j].firstSeen) {
			return states[i].firstSeen.Before(states[j].firstSeen)
		}
		return states[i].seq < states[j].seq
	})
}

// TraceSampleFraction deterministically maps a trace-id to [0,1). The mapping
// is stable across processes and independent of map iteration or time.
func TraceSampleFraction(traceID string) float64 {
	hash := fnv.New64a()
	_, _ = hash.Write([]byte(traceID))
	sum := hash.Sum64()
	return float64(sum>>11) / float64(uint64(1)<<53)
}

func deterministicSample(traceID string, percentage float64) bool {
	if percentage <= 0 {
		return false
	}
	if percentage >= 100 {
		return true
	}
	return TraceSampleFraction(traceID)*100 < percentage
}

type tokenBucket struct {
	rate     float64
	capacity float64
	tokens   float64
	last     time.Time
	started  bool
}

func (b *tokenBucket) allow(spans int, now time.Time) bool {
	if spans <= 0 {
		spans = 1
	}
	if !b.started {
		b.started = true
		b.last = now
		if b.tokens > b.capacity {
			b.tokens = b.capacity
		}
	} else if now.After(b.last) {
		elapsed := now.Sub(b.last).Seconds()
		b.tokens += elapsed * b.rate
		if b.tokens > b.capacity {
			b.tokens = b.capacity
		}
		b.last = now
	}
	if b.tokens < float64(spans) {
		return false
	}
	b.tokens -= float64(spans)
	return true
}
