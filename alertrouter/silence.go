package alertrouter

import (
	"errors"
	"regexp"
	"sort"
	"time"
)

// LabelMatcher matches one alert label.
//
// When Regexp is false, equality is used. When Regexp is true, Value is
// compiled as a Go regular expression applied against the full label value.
// A matcher referencing a label that the alert does not carry never matches.
type LabelMatcher struct {
	Name   string
	Value  string
	Regexp bool
}

// Silence is a time-bounded suppression rule matched against alert labels.
// All matchers must match for the silence to apply (AND semantics). A zero
// EndsAt means the silence stays active until explicitly deleted.
type Silence struct {
	ID        string
	Matchers  []LabelMatcher
	StartsAt  time.Time
	EndsAt    time.Time
	CreatedBy string
	Comment   string
}

type compiledMatcher struct {
	matcher LabelMatcher
	re      *regexp.Regexp
}

type storedSilence struct {
	silence  Silence
	matchers []compiledMatcher
}

// Validate checks the silence definition.
func (s Silence) Validate() error {
	if s.ID == "" {
		return errors.New("alertrouter: silence id is required")
	}
	if len(s.Matchers) == 0 {
		return errors.New("alertrouter: silence needs at least one matcher")
	}
	if s.StartsAt.IsZero() {
		return errors.New("alertrouter: silence StartsAt is required")
	}
	for _, m := range s.Matchers {
		if m.Name == "" {
			return errors.New("alertrouter: silence matcher name is required")
		}
		if m.Regexp {
			if _, err := regexp.Compile(m.Value); err != nil {
				return err
			}
		}
	}
	return nil
}

func (s storedSilence) activeAt(now time.Time) bool {
	if now.Before(s.silence.StartsAt) {
		return false
	}
	if !s.silence.EndsAt.IsZero() && !now.Before(s.silence.EndsAt) {
		return false
	}
	return true
}

func (s storedSilence) matches(labels map[string]string) bool {
	for _, cm := range s.matchers {
		value, ok := labels[cm.matcher.Name]
		if !ok {
			return false
		}
		if cm.re != nil {
			if !cm.re.MatchString(value) {
				return false
			}
			continue
		}
		if value != cm.matcher.Value {
			return false
		}
	}
	return true
}

func compileSilence(s Silence) (storedSilence, error) {
	if err := s.Validate(); err != nil {
		return storedSilence{}, err
	}
	compiled := make([]compiledMatcher, 0, len(s.Matchers))
	for _, m := range s.Matchers {
		cm := compiledMatcher{matcher: m}
		if m.Regexp {
			re, err := regexp.Compile(m.Value)
			if err != nil {
				return storedSilence{}, err
			}
			cm.re = re
		}
		compiled = append(compiled, cm)
	}
	return storedSilence{silence: s, matchers: compiled}, nil
}

// SilenceInfo is a read-only view of a registered silence.
type SilenceInfo struct {
	ID        string
	Matchers  []LabelMatcher
	StartsAt  time.Time
	EndsAt    time.Time
	CreatedBy string
	Comment   string
}

func (s Silence) info() SilenceInfo {
	matchers := make([]LabelMatcher, len(s.Matchers))
	copy(matchers, s.Matchers)
	return SilenceInfo{
		ID:        s.ID,
		Matchers:  matchers,
		StartsAt:  s.StartsAt,
		EndsAt:    s.EndsAt,
		CreatedBy: s.CreatedBy,
		Comment:   s.Comment,
	}
}

// ListSilences returns registered silences sorted by id.
func (e *Engine) ListSilences() []SilenceInfo {
	e.mu.Lock()
	defer e.mu.Unlock()
	ids := make([]string, 0, len(e.silences))
	for id := range e.silences {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	out := make([]SilenceInfo, 0, len(ids))
	for _, id := range ids {
		out = append(out, e.silences[id].silence.info())
	}
	return out
}
