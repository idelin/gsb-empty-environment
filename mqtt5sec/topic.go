package mqtt5sec

import (
	"errors"
	"strings"
	"unicode/utf8"
)

var (
	// ErrEmptyTopic is returned for empty topic names/filters.
	ErrEmptyTopic = errors.New("mqtt5sec: topic must not be empty")
	// ErrInvalidTopicWildcard marks a misplaced '+' or '#'.
	ErrInvalidTopicWildcard = errors.New("mqtt5sec: invalid wildcard placement in topic")
	// ErrInvalidTopic marks NUL bytes or non-UTF-8 topic content.
	ErrInvalidTopic = errors.New("mqtt5sec: invalid topic encoding")
	// ErrNotSharedSubscription is returned when a filter is not a $share filter.
	ErrNotSharedSubscription = errors.New("mqtt5sec: not a shared subscription filter")
	// ErrInvalidSharedSubscription marks a malformed $share/{group}/{filter}.
	ErrInvalidSharedSubscription = errors.New("mqtt5sec: malformed shared subscription")
)

// SystemPrefix is the reserved broker system-topic prefix.
const SystemPrefix = "$SYS/"

// ValidateTopicName validates a PUBLISH topic name: no wildcards, non-empty,
// valid UTF-8 without NUL.
func ValidateTopicName(topic string) error {
	if topic == "" {
		return ErrEmptyTopic
	}
	if !utf8.ValidString(topic) {
		return ErrInvalidTopic
	}
	for i := 0; i < len(topic); i++ {
		switch topic[i] {
		case 0:
			return ErrInvalidTopic
		case '+', '#':
			return ErrInvalidTopicWildcard
		}
	}
	return nil
}

// ValidateTopicFilter validates a subscription filter. Wildcards are allowed
// only as an entire level ('+' alone, or a terminal '#' alone).
func ValidateTopicFilter(filter string) error {
	if filter == "" {
		return ErrEmptyTopic
	}
	if !utf8.ValidString(filter) {
		return ErrInvalidTopic
	}
	levels := strings.Split(filter, "/")
	for i, level := range levels {
		switch {
		case level == "#":
			// '#' is only valid as the final level.
			if i != len(levels)-1 {
				return ErrInvalidTopicWildcard
			}
		case level == "+":
			// A standalone '+' matches exactly one level and is always valid.
		case strings.ContainsAny(level, "+#"):
			// Wildcards must occupy an entire level.
			return ErrInvalidTopicWildcard
		case strings.ContainsRune(level, 0):
			return ErrInvalidTopic
		}
	}
	return nil
}

// IsSystemTopic reports whether topic lives under the reserved $SYS/ prefix.
func IsSystemTopic(topic string) bool {
	return strings.HasPrefix(topic, SystemPrefix)
}

// MatchTopic reports whether the subscription filter matches the concrete
// topic name. Matching is level based and enforces MQTT 5.0 section 4.7.2
// plus a strict per-level rule: a wildcard level ('+' or '#') never matches
// any level that begins with '$', so '#'/'+' can never reach '$SYS/...' or
// other '$'-prefixed namespaces. '$'-prefixed topics are only reachable via
// filters whose first level is the literal '$...'.
func MatchTopic(filter, topic string) bool {
	if err := ValidateTopicFilter(filter); err != nil {
		return false
	}
	if err := ValidateTopicName(topic); err != nil {
		return false
	}
	f := strings.Split(filter, "/")
	t := strings.Split(topic, "/")
	return matchLevels(f, t)
}

func matchLevels(filter, topic []string) bool {
	for i, fl := range filter {
		if fl == "#" {
			// '#' matches the remainder, but never a '$'-prefixed level and
			// only at a level boundary that exists.
			if i >= len(topic) {
				return true
			}
			return !strings.HasPrefix(topic[i], "$")
		}
		if i >= len(topic) {
			return false
		}
		tl := topic[i]
		switch {
		case fl == "+":
			if strings.HasPrefix(tl, "$") {
				return false
			}
		case fl != tl:
			return false
		}
	}
	return len(topic) == len(filter)
}

// SharedSubscription is a parsed $share/{ShareName}/{filter} filter.
type SharedSubscription struct {
	ShareName   string
	TopicFilter string
}

// ParseSharedSubscription parses a shared subscription filter per MQTT 5.0
// section 4.8.2. It returns ErrNotSharedSubscription if the filter does not
// start with a literal '$share/' level.
func ParseSharedSubscription(filter string) (*SharedSubscription, error) {
	levels := strings.Split(filter, "/")
	if levels[0] != "$share" {
		return nil, ErrNotSharedSubscription
	}
	if len(levels) < 3 {
		return nil, ErrInvalidSharedSubscription
	}
	shareName := levels[1]
	if shareName == "" || strings.ContainsAny(shareName, "+#") {
		return nil, ErrInvalidSharedSubscription
	}
	inner := strings.Join(levels[2:], "/")
	if inner == "" {
		return nil, ErrInvalidSharedSubscription
	}
	if strings.HasPrefix(inner, "$share/") {
		return nil, ErrInvalidSharedSubscription
	}
	if err := ValidateTopicFilter(inner); err != nil {
		return nil, err
	}
	return &SharedSubscription{ShareName: shareName, TopicFilter: inner}, nil
}
