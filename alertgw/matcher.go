package alertgw

import (
	"fmt"
	"regexp"
	"strconv"
	"strings"
)

// Op is a label matcher operator.
type Op string

const (
	// OpEqual matches labels whose value equals the matcher value ("=").
	OpEqual Op = "="
	// OpNotEqual matches labels whose value differs from the matcher value ("!=").
	OpNotEqual Op = "!="
	// OpRegexp matches labels whose value matches the anchored regular expression ("=~").
	OpRegexp Op = "=~"
	// OpNotRegexp matches labels whose value does not match the anchored regular expression ("!~").
	OpNotRegexp Op = "!~"
)

// Matcher is a single label matching rule. Regular expression matchers are
// fully anchored, matching the Prometheus/Alertmanager convention: the
// compiled expression is "^(?:value)$".
type Matcher struct {
	Name  string
	Op    Op
	Value string
	re    *regexp.Regexp
}

// NewMatcher builds a Matcher and compiles regular expressions eagerly so
// invalid patterns fail at construction time.
func NewMatcher(name string, op Op, value string) (Matcher, error) {
	m := Matcher{Name: name, Op: op, Value: value}
	switch op {
	case OpEqual, OpNotEqual:
	case OpRegexp, OpNotRegexp:
		re, err := regexp.Compile("^(?:" + value + ")$")
		if err != nil {
			return Matcher{}, fmt.Errorf("alertgw: invalid regular expression for matcher %s %s %q: %w", name, op, value, err)
		}
		m.re = re
	default:
		return Matcher{}, fmt.Errorf("alertgw: unknown matcher operator %q", op)
	}
	return m, nil
}

// MustNewMatcher is NewMatcher that panics on error; useful for static
// route construction in tests and simulations.
func MustNewMatcher(name string, op Op, value string) Matcher {
	m, err := NewMatcher(name, op, value)
	if err != nil {
		panic(err)
	}
	return m
}

// matcherExprRE anchors a legal label name followed by the operator and the
// raw value. Two-character operators are listed first so "=~" and "!~"
// are not split as "=".
var matcherExprRE = regexp.MustCompile(`^\s*([A-Za-z_][A-Za-z0-9_]*)\s*(!=|!~|=~|=)\s*(.*)$`)

// ParseMatcher parses a single matcher expression such as
// `severity=critical`, `env!~"prod|staging"` or `alertname=~"^CPU.*$"`.
// Surrounding double quotes are optional and are unescaped when present.
func ParseMatcher(expr string) (Matcher, error) {
	expr = strings.TrimSpace(expr)
	if expr == "" {
		return Matcher{}, fmt.Errorf("alertgw: empty matcher expression")
	}
	matches := matcherExprRE.FindStringSubmatch(expr)
	if matches == nil {
		return Matcher{}, fmt.Errorf("alertgw: cannot parse matcher %q", expr)
	}
	name := matches[1]
	op := Op(matches[2])
	value := strings.TrimSpace(matches[3])
	if len(value) >= 2 && value[0] == '"' && value[len(value)-1] == '"' {
		if unquoted, err := strconv.Unquote(value); err == nil {
			value = unquoted
		} else {
			value = value[1 : len(value)-1]
		}
	}
	return NewMatcher(name, op, value)
}

// Match reports whether the matcher matches the given label set. A missing
// label is observed as the empty string, so `foo!=bar` and `foo!~bar`
// match label sets that do not define foo (unless the pattern can match "").
func (m Matcher) Match(labels LabelSet) bool {
	value := labels[m.Name]
	switch m.Op {
	case OpEqual:
		return value == m.Value
	case OpNotEqual:
		return value != m.Value
	case OpRegexp:
		return m.re != nil && m.re.MatchString(value)
	case OpNotRegexp:
		return m.re == nil || !m.re.MatchString(value)
	default:
		return false
	}
}

// MatchAll reports whether every matcher matches (an empty matcher list
// matches every label set).
func MatchAll(matchers []Matcher, labels LabelSet) bool {
	for _, m := range matchers {
		if !m.Match(labels) {
			return false
		}
	}
	return true
}
