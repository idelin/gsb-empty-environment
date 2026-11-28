package tailsampling

import (
	"fmt"
	"hash/fnv"
	"regexp"
	"time"
)

// EvalContext carries per-evaluation inputs that are not part of the trace.
type EvalContext struct {
	Now time.Time
}

// Policy evaluates a buffered trace to a four-state decision.
type Policy interface {
	// Evaluate must be side-effect free except for stateful quota policies,
	// whose token consumption is part of their documented semantics.
	Evaluate(ctx EvalContext, trace *Trace) Decision
	// Name identifies the policy in diagnostics and composite allocation.
	Name() string
}

// namedPolicy provides the common Name implementation.
type namedPolicy struct {
	name string
}

func (p namedPolicy) Name() string {
	return p.name
}

// StatusCodePolicy samples when any span in the trace has a matching status.
type StatusCodePolicy struct {
	namedPolicy
	codes map[StatusCode]struct{}
}

// NewStatusCodePolicy builds a policy matching the provided status codes.
func NewStatusCodePolicy(name string, codes ...StatusCode) *StatusCodePolicy {
	allowed := make(map[StatusCode]struct{}, len(codes))
	for _, code := range codes {
		allowed[code] = struct{}{}
	}
	return &StatusCodePolicy{namedPolicy: namedPolicy{name: name}, codes: allowed}
}

// Evaluate returns Sampled when at least one span status matches.
func (p *StatusCodePolicy) Evaluate(_ EvalContext, trace *Trace) Decision {
	for code := range p.codes {
		if trace.HasStatusCode(code) {
			return Sampled
		}
	}
	return NotSampled
}

// LatencyPolicy samples based on whole-chain max(end)-min(start).
type LatencyPolicy struct {
	namedPolicy
	threshold time.Duration
}

// NewLatencyPolicy builds a policy sampling traces slower than threshold.
func NewLatencyPolicy(name string, threshold time.Duration) *LatencyPolicy {
	return &LatencyPolicy{namedPolicy: namedPolicy{name: name}, threshold: threshold}
}

// Evaluate returns Sampled when the trace duration reaches the threshold.
func (p *LatencyPolicy) Evaluate(_ EvalContext, trace *Trace) Decision {
	if trace.Duration() >= p.threshold {
		return Sampled
	}
	return NotSampled
}

// StringAttributePolicy matches a string span attribute exactly or by regex.
type StringAttributePolicy struct {
	namedPolicy
	key         string
	values      map[string]struct{}
	pattern     string
	regex       *regexp.Regexp
	invertMatch bool
}

// StringAttributeOption customizes a string attribute policy.
type StringAttributeOption func(*StringAttributePolicy)

// WithExactValues restricts matches to the given attribute values.
func WithExactValues(values ...string) StringAttributeOption {
	return func(p *StringAttributePolicy) {
		if p.values == nil {
			p.values = make(map[string]struct{}, len(values))
		}
		for _, value := range values {
			p.values[value] = struct{}{}
		}
	}
}

// WithRegex matches attribute values against pattern (RE2 via stdlib).
func WithRegex(pattern string) StringAttributeOption {
	return func(p *StringAttributePolicy) {
		p.pattern = pattern
	}
}

// WithInvertMatch flips Sampled/NotSampled into the inverted decision states.
func WithInvertMatch() StringAttributeOption {
	return func(p *StringAttributePolicy) {
		p.invertMatch = true
	}
}

// NewStringAttributePolicy compiles a string attribute policy.
func NewStringAttributePolicy(name, key string, options ...StringAttributeOption) (*StringAttributePolicy, error) {
	policy := &StringAttributePolicy{
		namedPolicy: namedPolicy{name: name},
		key:         key,
	}
	for _, option := range options {
		option(policy)
	}
	if policy.pattern != "" {
		compiled, err := regexp.Compile(policy.pattern)
		if err != nil {
			return nil, fmt.Errorf("%w %q: %v", errRegexCompile, policy.pattern, err)
		}
		policy.regex = compiled
	}
	if policy.regex == nil && len(policy.values) == 0 {
		return nil, fmt.Errorf("%w: %q requires values or a regex", errInvalidConfig, key)
	}
	return policy, nil
}

// Evaluate inspects every span attribute until a match is found.
func (p *StringAttributePolicy) Evaluate(_ EvalContext, trace *Trace) Decision {
	matched := false
	for _, span := range trace.Spans() {
		value, ok := span.StringAttribute(p.key)
		if !ok {
			continue
		}
		if p.matches(value) {
			matched = true
			break
		}
	}
	if !matched {
		if p.invertMatch {
			return InvertSampled
		}
		return NotSampled
	}
	if p.invertMatch {
		return InvertNotSampled
	}
	return Sampled
}

func (p *StringAttributePolicy) matches(value string) bool {
	if p.regex != nil && p.regex.MatchString(value) {
		return true
	}
	_, ok := p.values[value]
	return ok
}

// probabilisticMaxThreshold is the exclusive FNV-1a hash boundary.
const probabilisticMaxThreshold uint32 = 4294967295

// ProbabilisticPolicy deterministically samples by TraceID hash.
type ProbabilisticPolicy struct {
	namedPolicy
	percentage float64
	threshold  uint32
}

// NewProbabilisticPolicy builds a policy with samplingPercentage in [0,100].
func NewProbabilisticPolicy(name string, samplingPercentage float64) (*ProbabilisticPolicy, error) {
	if samplingPercentage < 0 || samplingPercentage > 100 {
		return nil, fmt.Errorf("%w: percentage %v out of range", errInvalidConfig, samplingPercentage)
	}
	return &ProbabilisticPolicy{
		namedPolicy: namedPolicy{name: name},
		percentage:  samplingPercentage,
		threshold:   uint32(float64(probabilisticMaxThreshold) * samplingPercentage / 100),
	}, nil
}

// Evaluate hashes the TraceID with FNV-1a, giving stable per-trace decisions.
func (p *ProbabilisticPolicy) Evaluate(_ EvalContext, trace *Trace) Decision {
	switch {
	case p.percentage <= 0:
		return NotSampled
	case p.percentage >= 100:
		return Sampled
	}
	hasher := fnv.New32a()
	_, _ = hasher.Write(trace.ID[:])
	if hasher.Sum32() < p.threshold {
		return Sampled
	}
	return NotSampled
}

// RateLimitingPolicy is a token-bucket policy allowing spansPerSecond matches.
type RateLimitingPolicy struct {
	namedPolicy
	spansPerSecond float64
	bucket         *tokenBucket
}

// NewRateLimitingPolicy builds a burst-capable token bucket policy.
func NewRateLimitingPolicy(name string, spansPerSecond float64) (*RateLimitingPolicy, error) {
	if spansPerSecond < 0 {
		return nil, fmt.Errorf("%w: rate %v must be non-negative", errInvalidConfig, spansPerSecond)
	}
	return &RateLimitingPolicy{
		namedPolicy:    namedPolicy{name: name},
		spansPerSecond: spansPerSecond,
		bucket:         newTokenBucket(spansPerSecond, time.Time{}),
	}, nil
}

// Evaluate consumes a token on each positive match.
func (p *RateLimitingPolicy) Evaluate(ctx EvalContext, _ *Trace) Decision {
	if p.bucket.tryTake(ctx.Now) {
		return Sampled
	}
	return NotSampled
}
