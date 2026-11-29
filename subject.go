package jetstream

import "strings"

// SubjectMatches reports whether subject matches a NATS subject filter.
//
// A literal token matches exactly, "*" matches exactly one token, and ">"
// matches one or more trailing tokens. ">" is only valid as the final token.
func SubjectMatches(filter, subject string) bool {
	if filter == "" || subject == "" {
		return filter == subject
	}
	filterTokens := strings.Split(filter, ".")
	subjectTokens := strings.Split(subject, ".")
	for i, token := range filterTokens {
		if token == ">" {
			return i == len(filterTokens)-1 && i < len(subjectTokens)
		}
		if i >= len(subjectTokens) {
			return false
		}
		if token != "*" && token != subjectTokens[i] {
			return false
		}
	}
	return len(filterTokens) == len(subjectTokens)
}

// IsValidSubject reports whether s is a valid concrete subject.
func IsValidSubject(s string) bool {
	if s == "" {
		return false
	}
	for _, token := range strings.Split(s, ".") {
		if token == "" || token == "*" || token == ">" {
			return false
		}
	}
	return true
}

// IsValidSubjectFilter reports whether s is a valid subject filter. A filter
// may contain "*" and a trailing ">".
func IsValidSubjectFilter(s string) bool {
	if s == "" {
		return false
	}
	tokens := strings.Split(s, ".")
	for i, token := range tokens {
		if token == "" {
			return false
		}
		if token == ">" && i != len(tokens)-1 {
			return false
		}
	}
	return true
}

func matchesAny(filters []string, subject string) bool {
	if len(filters) == 0 {
		return true
	}
	for _, filter := range filters {
		if SubjectMatches(filter, subject) {
			return true
		}
	}
	return false
}
