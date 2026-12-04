package selectorindex

import (
	"fmt"
	"regexp"
	"strings"
)

const (
	// MaxLabelNameLength is the maximum length of the name segment of a label key.
	MaxLabelNameLength = 63
	// MaxLabelValueLength is the maximum length of a label value.
	MaxLabelValueLength = 63
	// MaxDNSDomainLength is the maximum length of an optional DNS subdomain prefix.
	MaxDNSDomainLength = 253
)

var (
	dnsSubdomainPattern  = regexp.MustCompile(`^[a-z0-9](?:[-a-z0-9]*[a-z0-9])?(?:\.[a-z0-9](?:[-a-z0-9]*[a-z0-9])?)*$`)
	qualifiedNamePattern = regexp.MustCompile(`^[A-Za-z0-9](?:[-A-Za-z0-9_.]*[A-Za-z0-9])?$`)
	labelValuePattern    = regexp.MustCompile(`^[A-Za-z0-9](?:[-A-Za-z0-9_.]*[A-Za-z0-9])?$`)
	fieldSegmentPattern  = regexp.MustCompile(`^[A-Za-z0-9_](?:[A-Za-z0-9_-]*[A-Za-z0-9_])?$`)
)

// LabelKey is a validated Kubernetes label key: an optional DNS subdomain
// prefix, a slash, and a qualified name segment.
type LabelKey struct {
	Prefix string
	Name   string
}

// ParseLabelKey validates and parses a Kubernetes label key.
func ParseLabelKey(input string) (LabelKey, error) {
	if input == "" {
		return LabelKey{}, &ParseError{Position: 0, Message: "label key must not be empty"}
	}

	parts := strings.Split(input, "/")
	if len(parts) > 2 {
		return LabelKey{}, &ParseError{Position: strings.Index(input, "/"), Message: "label key must contain at most one '/'"}
	}

	key := LabelKey{Name: parts[0]}
	if len(parts) == 2 {
		if parts[0] == "" {
			return LabelKey{}, &ParseError{Position: 0, Message: "label key prefix before '/' must not be empty"}
		}
		key.Prefix = parts[0]
		key.Name = parts[1]
	}

	if key.Prefix != "" {
		if len(key.Prefix) > MaxDNSDomainLength || !dnsSubdomainPattern.MatchString(key.Prefix) {
			return LabelKey{}, &ParseError{Position: 0, Message: fmt.Sprintf("invalid DNS subdomain prefix %q", key.Prefix)}
		}
	}
	if key.Name == "" || len(key.Name) > MaxLabelNameLength || !qualifiedNamePattern.MatchString(key.Name) {
		return LabelKey{}, &ParseError{Position: len(input) - len(key.Name), Message: fmt.Sprintf("invalid label name %q", key.Name)}
	}
	return key, nil
}

// String returns the canonical textual form of the key.
func (k LabelKey) String() string {
	if k.Prefix == "" {
		return k.Name
	}
	return k.Prefix + "/" + k.Name
}

// ValidateLabelValue reports whether value is a valid Kubernetes label value.
// The empty string is valid.
func ValidateLabelValue(value string) error {
	if len(value) > MaxLabelValueLength {
		return fmt.Errorf("label value %q exceeds maximum length %d", value, MaxLabelValueLength)
	}
	if value == "" {
		return nil
	}
	if !labelValuePattern.MatchString(value) {
		return fmt.Errorf("invalid label value %q", value)
	}
	return nil
}

// ValidateFieldPath validates a dot-separated field path such as
// status.phase or spec.nodeName.
func ValidateFieldPath(path string) error {
	if path == "" {
		return fmt.Errorf("field path must not be empty")
	}
	segments := strings.Split(path, ".")
	for _, segment := range segments {
		if segment == "" || !fieldSegmentPattern.MatchString(segment) {
			return fmt.Errorf("invalid field path segment %q in %q", segment, path)
		}
	}
	return nil
}

// ParseError describes a selector syntax or validation failure.
type ParseError struct {
	Position int
	Message  string
}

func (e *ParseError) Error() string {
	return fmt.Sprintf("selectorindex: invalid selector at position %d: %s", e.Position, e.Message)
}
