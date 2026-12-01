package slo

import (
	"errors"
	"fmt"
	"regexp"
	"strings"
	"sync"
	"time"
)

// MatcherOp identifies a label matching operator.
type MatcherOp int

const (
	// OpEqual is name=value (label must exist and equal value).
	OpEqual MatcherOp = iota
	// OpNotEqual is name!=value (matches when absent or different).
	OpNotEqual
	// OpRegex is name=~regexp (Go regexp, anchored-ish as written).
	OpRegex
	// OpNotRegex is name!~regexp.
	OpNotRegex
)

// Matcher matches alert labels. Regex matchers compile their pattern once.
type Matcher struct {
	Name  string
	Value string
	Op    MatcherOp
	re    *regexp.Regexp
}

// NewMatcher constructs a Matcher, compiling regex patterns when needed.
func NewMatcher(name, value string, op MatcherOp) (Matcher, error) {
	matcher := Matcher{Name: name, Value: value, Op: op}
	if op == OpRegex || op == OpNotRegex {
		compiled, err := regexp.Compile(value)
		if err != nil {
			return Matcher{}, fmt.Errorf("slo: invalid regexp %q for %s: %w", value, name, err)
		}
		matcher.re = compiled
	}
	return matcher, nil
}

// MustMatcher is NewMatcher that panics on invalid regex; intended for
// static configuration in tests and examples.
func MustMatcher(name, value string, op MatcherOp) Matcher {
	matcher, err := NewMatcher(name, value, op)
	if err != nil {
		panic(err)
	}
	return matcher
}

// ParseMatcher parses expressions such as "service=checkout",
// "severity!=page", "service=~pay|billing" and "alertname!~test.*".
func ParseMatcher(expr string) (Matcher, error) {
	operators := []struct {
		token string
		op    MatcherOp
	}{
		{"=~", OpRegex},
		{"!~", OpNotRegex},
		{"!=", OpNotEqual},
		{"=", OpEqual},
	}
	for _, candidate := range operators {
		if idx := strings.Index(expr, candidate.token); idx > 0 {
			name := strings.TrimSpace(expr[:idx])
			value := strings.TrimSpace(expr[idx+len(candidate.token):])
			if name == "" {
				return Matcher{}, fmt.Errorf("slo: matcher %q has empty label name", expr)
			}
			return NewMatcher(name, value, candidate.op)
		}
	}
	return Matcher{}, fmt.Errorf("slo: matcher %q has no operator (=, !=, =~, !~)", expr)
}

// MustParseMatcher parses a matcher expression and panics on error.
func MustParseMatcher(expr string) Matcher {
	matcher, err := ParseMatcher(expr)
	if err != nil {
		panic(err)
	}
	return matcher
}

// Matches reports whether the matcher matches the label set. Missing
// labels are treated as the empty string for != and regex operators.
func (m Matcher) Matches(labels map[string]string) bool {
	value, present := labels[m.Name]
	switch m.Op {
	case OpEqual:
		return present && value == m.Value
	case OpNotEqual:
		return !present || value != m.Value
	case OpRegex:
		return m.re != nil && m.re.MatchString(value)
	case OpNotRegex:
		return m.re != nil && !m.re.MatchString(value)
	default:
		return false
	}
}

// MatchAll reports whether every matcher matches the labels. An empty
// matcher list matches everything (used for a service-wide maintenance).
func MatchAll(matchers []Matcher, labels map[string]string) bool {
	for _, matcher := range matchers {
		if !matcher.Matches(labels) {
			return false
		}
	}
	return true
}

// Silence is a time-bounded maintenance window with label matchers.
// It is active on the half-open interval [StartsAt, EndsAt).
type Silence struct {
	ID        string
	Comment   string
	CreatedBy string
	StartsAt  time.Time
	EndsAt    time.Time
	Matchers  []Matcher
}

// Active reports whether now lies within [StartsAt, EndsAt).
func (s Silence) Active(now time.Time) bool {
	return !now.Before(s.StartsAt) && now.Before(s.EndsAt)
}

// Matches reports whether all matchers match labels and the silence is
// active at now.
func (s Silence) Matches(labels map[string]string, now time.Time) bool {
	return s.Active(now) && MatchAll(s.Matchers, labels)
}

// SilenceBook is a concurrency-safe collection of silences.
type SilenceBook struct {
	mu       sync.RWMutex
	silences map[string]Silence
	order    []string
}

// NewSilenceBook creates an empty SilenceBook.
func NewSilenceBook() *SilenceBook {
	return &SilenceBook{silences: make(map[string]Silence)}
}

// Add validates and stores a silence. A duplicate ID replaces the previous
// silence with that ID.
func (b *SilenceBook) Add(silence Silence) error {
	if strings.TrimSpace(silence.ID) == "" {
		return errors.New("slo: silence ID is required")
	}
	if !silence.EndsAt.After(silence.StartsAt) {
		return fmt.Errorf("slo: silence %q EndAt must be after StartAt", silence.ID)
	}
	for i, matcher := range silence.Matchers {
		if matcher.Name == "" {
			return fmt.Errorf("slo: silence %q matcher %d has empty name", silence.ID, i)
		}
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	if _, exists := b.silences[silence.ID]; !exists {
		b.order = append(b.order, silence.ID)
	}
	b.silences[silence.ID] = silence
	return nil
}

// Remove deletes a silence by ID; reports whether it existed.
func (b *SilenceBook) Remove(id string) bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	if _, exists := b.silences[id]; !exists {
		return false
	}
	delete(b.silences, id)
	next := b.order[:0]
	for _, existing := range b.order {
		if existing != id {
			next = append(next, existing)
		}
	}
	b.order = next
	return true
}

// List returns all silences in insertion order.
func (b *SilenceBook) List() []Silence {
	b.mu.RLock()
	defer b.mu.RUnlock()
	out := make([]Silence, 0, len(b.order))
	for _, id := range b.order {
		out = append(out, b.silences[id])
	}
	return out
}

// ActiveAt returns the silences active at now in insertion order.
func (b *SilenceBook) ActiveAt(now time.Time) []Silence {
	b.mu.RLock()
	defer b.mu.RUnlock()
	var out []Silence
	for _, id := range b.order {
		silence := b.silences[id]
		if silence.Active(now) {
			out = append(out, silence)
		}
	}
	return out
}

// FindMatch returns the first active silence whose matchers match labels.
func (b *SilenceBook) FindMatch(labels map[string]string, now time.Time) (Silence, bool) {
	b.mu.RLock()
	defer b.mu.RUnlock()
	for _, id := range b.order {
		silence := b.silences[id]
		if silence.Matches(labels, now) {
			return silence, true
		}
	}
	return Silence{}, false
}
