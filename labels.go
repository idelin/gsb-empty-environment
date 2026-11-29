package promql

import (
	"regexp"
	"sort"
	"strings"
)

// MetricName is the reserved label name containing a metric's name.
const MetricName = "__name__"

// Labels is an immutable-by-convention set of label names and values.
//
// Functions in this package always clone label sets before returning them.
// Callers that share a Labels value between multiple series must not mutate it
// while an evaluation is in progress.
type Labels map[string]string

// LabelSet is an alias kept for callers that prefer Prometheus' terminology.
type LabelSet = Labels

// Get returns the value of name, or the empty string when name is absent.
func (l Labels) Get(name string) string {
	return l[name]
}

// Has reports whether name is present.
func (l Labels) Has(name string) bool {
	_, ok := l[name]
	return ok
}

// Clone returns an independent copy of l.
func (l Labels) Clone() Labels {
	out := make(Labels, len(l))
	for name, value := range l {
		out[name] = value
	}
	return out
}

// Equal reports whether l and other contain exactly the same labels.
func (l Labels) Equal(other Labels) bool {
	if len(l) != len(other) {
		return false
	}
	for name, value := range l {
		if other[name] != value {
			return false
		}
	}
	return true
}

// Canonical returns a stable, unambiguous representation of l.
func (l Labels) Canonical() string {
	return canonicalLabels(l)
}

// String renders l in Prometheus-like notation. It is intended for diagnostics
// and stable test output, not for parsing.
func (l Labels) String() string {
	if len(l) == 0 {
		return "{}"
	}
	names := make([]string, 0, len(l))
	for name := range l {
		names = append(names, name)
	}
	sort.Strings(names)

	var b strings.Builder
	b.WriteByte('{')
	for i, name := range names {
		if i > 0 {
			b.WriteString(", ")
		}
		b.WriteString(name)
		b.WriteString(`="`)
		b.WriteString(escapeLabelValue(l[name]))
		b.WriteByte('"')
	}
	b.WriteByte('}')
	return b.String()
}

func cloneLabels(l Labels) Labels {
	if l == nil {
		return Labels{}
	}
	return l.Clone()
}

func canonicalLabels(l Labels) string {
	if len(l) == 0 {
		return ""
	}
	names := make([]string, 0, len(l))
	for name := range l {
		names = append(names, name)
	}
	sort.Strings(names)

	var b strings.Builder
	for _, name := range names {
		b.WriteString(itoa(len(name)))
		b.WriteByte(':')
		b.WriteString(name)
		b.WriteByte('=')
		value := l[name]
		b.WriteString(itoa(len(value)))
		b.WriteByte(':')
		b.WriteString(value)
		b.WriteByte(';')
	}
	return b.String()
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}

func escapeLabelValue(value string) string {
	if !strings.ContainsAny(value, `\"`+"\n") {
		return value
	}
	var b strings.Builder
	for _, r := range value {
		switch r {
		case '\\':
			b.WriteString(`\\`)
		case '"':
			b.WriteString(`\"`)
		case '\n':
			b.WriteString(`\n`)
		default:
			b.WriteRune(r)
		}
	}
	return b.String()
}

// MatchType identifies a PromQL label matcher operator.
type MatchType int

const (
	MatchEqual MatchType = iota
	MatchNotEqual
	MatchRegexp
	MatchNotRegexp
)

// Matcher is a single label predicate.
//
// Regular expression matchers are fully anchored, matching Prometheus'
// behavior: env=~"foo" is equivalent to env=~"^foo$".
type Matcher struct {
	Name  string
	Type  MatchType
	Value string
}

// MatchEqual returns an equality matcher.
func MatchEqualMatcher(name, value string) Matcher {
	return Matcher{Name: name, Type: MatchEqual, Value: value}
}

// MatchNotEqualMatcher returns an inequality matcher.
func MatchNotEqualMatcher(name, value string) Matcher {
	return Matcher{Name: name, Type: MatchNotEqual, Value: value}
}

// MatchRegexpMatcher returns a fully-anchored regular expression matcher.
func MatchRegexpMatcher(name, value string) Matcher {
	return Matcher{Name: name, Type: MatchRegexp, Value: value}
}

// MatchNotRegexpMatcher returns a negated, fully-anchored regular expression
// matcher.
func MatchNotRegexpMatcher(name, value string) Matcher {
	return Matcher{Name: name, Type: MatchNotRegexp, Value: value}
}

// Matches reports whether labels satisfy m. An invalid regular expression
// never matches.
func (m Matcher) Matches(l Labels) bool {
	value := l[m.Name]
	switch m.Type {
	case MatchEqual:
		return value == m.Value
	case MatchNotEqual:
		return value != m.Value
	case MatchRegexp:
		ok, err := fullRegexpMatch(m.Value, value)
		return err == nil && ok
	case MatchNotRegexp:
		ok, err := fullRegexpMatch(m.Value, value)
		return err == nil && !ok
	default:
		return false
	}
}

// Compile validates a regular-expression matcher. Other matcher types are
// always valid.
func (m Matcher) Compile() error {
	switch m.Type {
	case MatchRegexp, MatchNotRegexp:
		_, err := regexp.Compile("^(?:" + m.Value + ")$")
		return err
	default:
		return nil
	}
}

func fullRegexpMatch(pattern, value string) (bool, error) {
	re, err := regexp.Compile("^(?:" + pattern + ")$")
	if err != nil {
		return false, err
	}
	return re.MatchString(value), nil
}

// Selector is a conjunction of label matchers.
type Selector []Matcher

// Matches reports whether all matchers in s accept labels.
func (s Selector) Matches(l Labels) bool {
	for _, matcher := range s {
		if !matcher.Matches(l) {
			return false
		}
	}
	return true
}

// Compile validates all matchers in s.
func (s Selector) Compile() error {
	for _, matcher := range s {
		if err := matcher.Compile(); err != nil {
			return err
		}
	}
	return nil
}
