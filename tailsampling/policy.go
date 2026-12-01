package tailsampling

import (
	"errors"
	"fmt"
	"time"
)

// ErrInvalidConfig is wrapped by errors returned from NewEngine for invalid
// configuration.
var ErrInvalidConfig = errors.New("tailsampling: invalid configuration")

// AttributeRule forces sampling of a trace when all pairs in All match
// attribute values merged across the trace's spans. Multiple rules are
// OR-combined: a trace is kept if any rule matches.
type AttributeRule struct {
	// Name is an optional human-readable rule identifier used in logs/metrics.
	Name string
	// All is the combination of key/value pairs that must all match.
	All map[string]any
}

// RateLimitConfig configures the global per-second Trace quota. The token
// bucket gates only the deterministic hash-ratio branch; mandatory rules keep
// their guaranteed sampling and do not consume quota tokens.
type RateLimitConfig struct {
	// TracesPerSecond is the token refill rate. Zero disables the quota.
	TracesPerSecond float64
	// Burst is the maximum bucket size. Zero defaults to TracesPerSecond.
	Burst float64
}

// Config configures an Engine. The recommended starting point is DefaultConfig.
type Config struct {
	// Clock overrides the time source. nil uses RealClock; tests inject
	// FakeClock for deterministic virtual time.
	Clock Clock

	// DecisionWait is the aggregation window for a trace, measured from the
	// first span's arrival at the engine.
	DecisionWait time.Duration

	// ScanInterval is the tick interval of the Run decision loop. Manual
	// ProcessDue calls are unaffected by it.
	ScanInterval time.Duration

	// MaxMemoryBytes is the hard cap on bytes retained by active pending
	// traces. Crossing it triggers earliest-arrival eviction decisions.
	MaxMemoryBytes int64

	// SamplingRatio in [0,1] selects the fraction of non-mandatory traces via
	// deterministic TraceID hash. Zero means hash sampling is off (only
	// mandatory rules keep traces); one selects every hash candidate.
	SamplingRatio float64

	// SampleErrors forces every trace containing a StatusError span.
	SampleErrors bool

	// P99DurationThreshold forces traces whose end-to-end duration (earliest
	// span start to latest span end) is at least this value. Zero disables.
	P99DurationThreshold time.Duration

	// AttributeRules forces traces matching any rule.
	AttributeRules []AttributeRule

	// RateLimit is the optional global per-second quota for hash candidates.
	RateLimit RateLimitConfig

	// DecisionCacheSize is the fixed capacity of the decision cache.
	DecisionCacheSize int

	// DecisionCacheTTL is how long a final decision remains reusable for late
	// spans. It should exceed the expected late-arrival horizon.
	DecisionCacheTTL time.Duration

	// Sink receives decisions and retained spans. nil installs a no-op sink.
	// Implementations must be safe for concurrent use when Ingest is called
	// from multiple goroutines; Recorder is provided for tests and tooling.
	Sink Sink
}

const (
	defaultDecisionWait   = 30 * time.Second
	defaultScanInterval   = 100 * time.Millisecond
	defaultMaxMemoryBytes = 64 << 20 // 64 MiB
	defaultCacheSize      = 100000
	defaultCacheTTL       = 5 * time.Minute
)

// DefaultConfig returns a safe production-oriented configuration: 30s decision
// wait, 64 MiB memory cap, 100% hash ratio (effectively keep-all unless
// overridden), error sampling enabled and a 100k/5min decision cache.
func DefaultConfig() Config {
	return Config{
		DecisionWait:      defaultDecisionWait,
		ScanInterval:      defaultScanInterval,
		MaxMemoryBytes:    defaultMaxMemoryBytes,
		SamplingRatio:     1.0,
		SampleErrors:      true,
		DecisionCacheSize: defaultCacheSize,
		DecisionCacheTTL:  defaultCacheTTL,
	}
}

func (c *Config) applyDefaults() {
	if c.DecisionWait == 0 {
		c.DecisionWait = defaultDecisionWait
	}
	if c.ScanInterval == 0 {
		c.ScanInterval = defaultScanInterval
	}
	if c.MaxMemoryBytes == 0 {
		c.MaxMemoryBytes = defaultMaxMemoryBytes
	}
	if c.DecisionCacheSize == 0 {
		c.DecisionCacheSize = defaultCacheSize
	}
	if c.DecisionCacheTTL == 0 {
		c.DecisionCacheTTL = defaultCacheTTL
	}
	if c.RateLimit.TracesPerSecond > 0 && c.RateLimit.Burst == 0 {
		c.RateLimit.Burst = c.RateLimit.TracesPerSecond
	}
}

func (c Config) validate() error {
	if c.DecisionWait < 0 {
		return fmt.Errorf("%w: DecisionWait must be non-negative", ErrInvalidConfig)
	}
	if c.ScanInterval < 0 {
		return fmt.Errorf("%w: ScanInterval must be non-negative", ErrInvalidConfig)
	}
	if c.MaxMemoryBytes < 0 {
		return fmt.Errorf("%w: MaxMemoryBytes must be non-negative", ErrInvalidConfig)
	}
	if c.SamplingRatio < 0 || c.SamplingRatio > 1 {
		return fmt.Errorf("%w: SamplingRatio %v outside [0,1]", ErrInvalidConfig, c.SamplingRatio)
	}
	if c.DecisionCacheSize < 0 {
		return fmt.Errorf("%w: DecisionCacheSize must be non-negative", ErrInvalidConfig)
	}
	if c.DecisionCacheTTL < 0 {
		return fmt.Errorf("%w: DecisionCacheTTL must be non-negative", ErrInvalidConfig)
	}
	if c.RateLimit.TracesPerSecond < 0 || c.RateLimit.Burst < 0 {
		return fmt.Errorf("%w: RateLimit values must be non-negative", ErrInvalidConfig)
	}
	for i, rule := range c.AttributeRules {
		if len(rule.All) == 0 {
			return fmt.Errorf("%w: AttributeRules[%d].All must contain at least one pair", ErrInvalidConfig, i)
		}
	}
	return nil
}

// evaluateDecision runs the composite policy for one finalized trace. It is
// pure with respect to trace state except for the rate bucket consumption.
func evaluateDecision(cfg *Config, limiter *TokenBucket, now time.Time, trace *traceState) Decision {
	decision := Decision{
		TraceID:   trace.id,
		DecidedAt: now,
		SpanCount: len(trace.spans),
		Bytes:     trace.bytes,
	}

	if cfg.SampleErrors && traceHasError(trace.spans) {
		decision.Sampled = true
		decision.Reason = ReasonError
		return decision
	}
	if cfg.P99DurationThreshold > 0 {
		if duration := traceEndToEndDuration(trace.spans); duration >= cfg.P99DurationThreshold {
			decision.Sampled = true
			decision.Reason = ReasonLatency
			return decision
		}
	}
	if _, matched := matchAttributeRules(cfg.AttributeRules, trace.spans); matched {
		decision.Sampled = true
		decision.Reason = ReasonAttribute
		return decision
	}

	if HashRatioMatch(trace.id, cfg.SamplingRatio) {
		if limiter != nil && !limiter.Allow(now) {
			decision.Sampled = false
			decision.Reason = ReasonRateLimited
			return decision
		}
		decision.Sampled = true
		decision.Reason = ReasonHashRatio
		return decision
	}

	decision.Sampled = false
	decision.Reason = ReasonHashRatioMiss
	return decision
}

func traceHasError(spans []*Span) bool {
	for _, span := range spans {
		if span != nil && span.Status == StatusError {
			return true
		}
	}
	return false
}

// traceEndToEndDuration returns the span of time from the earliest known start
// to the latest known end across the trace. Missing endpoints fall back to the
// longest individual span duration.
func traceEndToEndDuration(spans []*Span) time.Duration {
	var earliestStart, latestEnd time.Time
	hasStart, hasEnd := false, false
	var longest time.Duration
	for _, span := range spans {
		if span == nil {
			continue
		}
		if d := span.Duration(); d > longest {
			longest = d
		}
		if !span.StartTime.IsZero() {
			if !hasStart || span.StartTime.Before(earliestStart) {
				earliestStart = span.StartTime
			}
			hasStart = true
		}
		if !span.EndTime.IsZero() {
			if !hasEnd || span.EndTime.After(latestEnd) {
				latestEnd = span.EndTime
			}
			hasEnd = true
		}
	}
	if hasStart && hasEnd {
		if d := latestEnd.Sub(earliestStart); d > 0 {
			return d
		}
	}
	return longest
}

func matchAttributeRules(rules []AttributeRule, spans []*Span) (AttributeRule, bool) {
	if len(rules) == 0 {
		return AttributeRule{}, false
	}
	merged := make(map[string]any)
	for _, span := range spans {
		if span == nil {
			continue
		}
		for key, value := range span.Attributes {
			if _, exists := merged[key]; !exists {
				merged[key] = value
			}
		}
	}
	for _, rule := range rules {
		if attributeRuleMatches(rule, merged) {
			return rule, true
		}
	}
	return AttributeRule{}, false
}

func attributeRuleMatches(rule AttributeRule, attributes map[string]any) bool {
	if len(rule.All) == 0 {
		return false
	}
	for key, wanted := range rule.All {
		got, ok := attributes[key]
		if !ok || !attributeValuesEqual(got, wanted) {
			return false
		}
	}
	return true
}

// attributeValuesEqual compares scalar attribute values, normalizing the
// various Go numeric kinds so int(500) matches int64(500) and float64(500).
func attributeValuesEqual(got, wanted any) bool {
	gotNum, gotIsNum := numericAsFloat(got)
	wantNum, wantIsNum := numericAsFloat(wanted)
	if gotIsNum && wantIsNum {
		return gotNum == wantNum
	}
	return got == wanted
}

func numericAsFloat(v any) (float64, bool) {
	switch x := v.(type) {
	case int:
		return float64(x), true
	case int8:
		return float64(x), true
	case int16:
		return float64(x), true
	case int32:
		return float64(x), true
	case int64:
		return float64(x), true
	case uint:
		return float64(x), true
	case uint8:
		return float64(x), true
	case uint16:
		return float64(x), true
	case uint32:
		return float64(x), true
	case uint64:
		return float64(x), true
	case float32:
		return float64(x), true
	case float64:
		return x, true
	default:
		return 0, false
	}
}
