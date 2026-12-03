package apf

import (
	"sort"
	"strings"
)

// Classifier evaluates FlowSchemas against requests. Schemas are kept sorted
// by MatchingPrecedence ascending (name ascending as a deterministic tie
// break); the first matching schema wins, exactly as APF specifies.
type Classifier struct {
	schemas []FlowSchema
}

// NewClassifier builds a Classifier from the given schemas. The input slice is
// not retained; the returned classifier owns a sorted copy.
func NewClassifier(schemas []FlowSchema) *Classifier {
	out := make([]FlowSchema, len(schemas))
	copy(out, schemas)
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].MatchingPrecedence != out[j].MatchingPrecedence {
			return out[i].MatchingPrecedence < out[j].MatchingPrecedence
		}
		return out[i].Name < out[j].Name
	})
	return &Classifier{schemas: out}
}

// Schemas returns the sorted schemas in precedence order.
func (c *Classifier) Schemas() []FlowSchema {
	out := make([]FlowSchema, len(c.schemas))
	copy(out, c.schemas)
	return out
}

// Classify returns the first matching schema and its computed distinguisher.
// The boolean is false when no schema matches.
func (c *Classifier) Classify(req Request) (FlowSchema, string, bool) {
	for i := range c.schemas {
		fs := &c.schemas[i]
		if fs.matches(req) {
			return *fs, Distinguisher(fs, req), true
		}
	}
	return FlowSchema{}, "", false
}

// Distinguisher computes the flow key for a schema and request. A nil method
// or unknown type yields the empty string.
func Distinguisher(fs *FlowSchema, req Request) string {
	if fs == nil || fs.Distinguisher == nil {
		return ""
	}
	switch fs.Distinguisher.Type {
	case DistinguisherByUser:
		return req.Username
	case DistinguisherByNamespace:
		return req.Namespace
	default:
		return ""
	}
}

// matches reports whether the schema matches the request via any rule.
func (fs *FlowSchema) matches(req Request) bool {
	for i := range fs.Rules {
		if fs.Rules[i].matches(req) {
			return true
		}
	}
	return false
}

// matches implements APF policy-rule semantics: subjects must match AND the
// request's resource or non-resource branch must match one rule entry. A rule
// that declares only subjects (no resource/non-resource rule lists) matches
// every request whose subjects match, which is the natural subject-scoped
// form used by gateway integrations.
func (r PolicyRule) matches(req Request) bool {
	if len(r.Subjects) > 0 && !subjectsMatch(r.Subjects, req) {
		return false
	}
	if len(r.ResourceRules) == 0 && len(r.NonResourceRules) == 0 {
		return true
	}
	if req.IsNonResource() {
		return anyNonResourceRule(r.NonResourceRules, req.NonResourceURL())
	}
	return anyResourceRule(r.ResourceRules, req)
}

func subjectsMatch(subjects []Subject, req Request) bool {
	for i := range subjects {
		if subjectMatches(subjects[i], req) {
			return true
		}
	}
	return false
}

func subjectMatches(s Subject, req Request) bool {
	switch s.Kind {
	case SubjectUser:
		return patternMatches(s.Name, req.Username)
	case SubjectGroup:
		if s.Name == "*" {
			return true
		}
		for _, group := range req.Groups {
			if group == s.Name {
				return true
			}
		}
		return false
	case SubjectServiceAccount:
		if req.ServiceAccountName != "" {
			if s.Name != req.ServiceAccountName {
				return false
			}
			return s.Namespace == "" || s.Namespace == req.ServiceAccountNamespace
		}
		// Also accept the canonical Kubernetes username form.
		const prefix = "system:serviceaccount:"
		if strings.HasPrefix(req.Username, prefix) {
			rest := strings.TrimPrefix(req.Username, prefix)
			ns, name, ok := strings.Cut(rest, ":")
			if !ok {
				return false
			}
			return s.Name == name && (s.Namespace == "" || s.Namespace == ns)
		}
		return false
	default:
		return false
	}
}

func anyResourceRule(rules []ResourceRule, req Request) bool {
	for i := range rules {
		rule := &rules[i]
		if !listMatches(rule.APIGroups, req.APIGroup) {
			continue
		}
		if !listMatches(rule.Resources, req.Resource) {
			continue
		}
		if !listMatches(rule.Verbs, req.Verb) {
			continue
		}
		if !listMatches(rule.Namespaces, req.Namespace) {
			continue
		}
		return true
	}
	return false
}

func anyNonResourceRule(rules []NonResourceRule, path string) bool {
	for i := range rules {
		for _, pattern := range rules[i].Paths {
			if pathPatternMatches(pattern, path) {
				return true
			}
		}
	}
	return false
}

// listMatches is OR over patterns; an empty pattern list is unconstrained.
func listMatches(patterns []string, value string) bool {
	if len(patterns) == 0 {
		return true
	}
	for _, pattern := range patterns {
		if patternMatches(pattern, value) {
			return true
		}
	}
	return false
}

// patternMatches implements exact equality plus the single "*" wildcard.
func patternMatches(pattern, value string) bool {
	return pattern == "*" || pattern == value
}

// pathPatternMatches supports exact paths, the full "*" wildcard and an APF
// style trailing "/*" prefix match for non-resource URLs.
func pathPatternMatches(pattern, path string) bool {
	if pattern == "*" || pattern == path {
		return true
	}
	if strings.HasSuffix(pattern, "/*") {
		prefix := strings.TrimSuffix(pattern, "*") // e.g. "/api/*" -> "/api/"
		return strings.HasPrefix(path, prefix)
	}
	return false
}
