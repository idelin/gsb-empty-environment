// Package tailsampling provides a zero-dependency, in-process implementation
// of the pieces needed by an observability tail-sampling pipeline:
//
//   - strict W3C Trace Context parsing and validation;
//   - out-of-order trace-tree assembly, including orphan stitching and cycle
//     breaking diagnostics;
//   - per-clock-domain skew correction with non-negative network-delay
//     constraints;
//   - stateful, deterministic multi-policy tail sampling with bounded memory.
//
// All time values stored in spans are Unix nanoseconds. The package keeps raw
// timestamps intact and exposes corrected timestamps separately, which makes
// correction idempotent when spans arrive out of order.
package tailsampling

import (
	"bytes"
	"encoding/hex"
	"errors"
	"fmt"
	"strings"
)

const (
	traceParentVersion = "00"
	maxTraceStateItems = 32
	maxTraceStateValue = 256
)

// TraceStateMember is one ordered key/value pair from a W3C tracestate header.
// Keys are validated and normalized by the parser; values are preserved
// byte-for-byte apart from the surrounding list whitespace.
type TraceStateMember struct {
	Key   string
	Value string
}

// String returns the canonical key=value representation.
func (m TraceStateMember) String() string {
	return m.Key + "=" + m.Value
}

// TraceContext is a validated and normalized W3C trace context.
//
// Version is always "00" for contexts produced by this package. TraceID and
// ParentID are raw big-endian bytes. Flags preserves all eight bits; bit 0 is
// the sampled flag.
type TraceContext struct {
	Version    string
	TraceID    [16]byte
	ParentID   [8]byte
	Flags      byte
	TraceState []TraceStateMember
}

// Sampled reports whether the sampled trace flag is set.
func (tc TraceContext) Sampled() bool {
	return tc.Flags&0x01 != 0
}

// TraceIDHex returns the canonical lowercase 32-character trace-id.
func (tc TraceContext) TraceIDHex() string {
	return hex.EncodeToString(tc.TraceID[:])
}

// ParentIDHex returns the canonical lowercase 16-character parent-id.
func (tc TraceContext) ParentIDHex() string {
	return hex.EncodeToString(tc.ParentID[:])
}

// TraceParent returns the canonical version 00 traceparent header value.
func (tc TraceContext) TraceParent() string {
	return fmt.Sprintf("%s-%s-%s-%02x", tc.Version, tc.TraceIDHex(), tc.ParentIDHex(), tc.Flags)
}

// TraceStateString returns the canonical comma-joined tracestate value while
// preserving the original member order.
func (tc TraceContext) TraceStateString() string {
	if len(tc.TraceState) == 0 {
		return ""
	}
	var b strings.Builder
	for i, member := range tc.TraceState {
		if i > 0 {
			b.WriteByte(',')
		}
		b.WriteString(member.String())
	}
	return b.String()
}

// ParseTraceContext validates and parses a traceparent and an optional
// tracestate header. traceparent must use the strict W3C lowercase-hex form.
func ParseTraceContext(traceparent, tracestate string) (TraceContext, error) {
	tc, err := ParseTraceParent(traceparent)
	if err != nil {
		return TraceContext{}, err
	}
	members, err := ParseTraceState(tracestate)
	if err != nil {
		return TraceContext{}, fmt.Errorf("tracestate: %w", err)
	}
	tc.TraceState = members
	return tc, nil
}

// ParseTraceParent validates a version-00 W3C traceparent header.
//
// It rejects uppercase hexadecimal, surrounding whitespace, unknown versions,
// all-zero trace-id or parent-id values, and fixed-field length violations.
func ParseTraceParent(traceparent string) (TraceContext, error) {
	if len(traceparent) != 55 {
		return TraceContext{}, fmt.Errorf("traceparent must be exactly 55 bytes, got %d", len(traceparent))
	}
	if traceparent[2] != '-' || traceparent[35] != '-' || traceparent[52] != '-' {
		return TraceContext{}, errors.New("traceparent has invalid hyphen separators")
	}
	if traceparent[0:2] != traceParentVersion {
		return TraceContext{}, fmt.Errorf("unsupported traceparent version %q", traceparent[0:2])
	}
	if !isLowerHexString(traceparent[3:35]) {
		return TraceContext{}, errors.New("trace-id must be 32 lowercase hexadecimal characters")
	}
	if !isLowerHexString(traceparent[36:52]) {
		return TraceContext{}, errors.New("parent-id must be 16 lowercase hexadecimal characters")
	}
	if !isLowerHexString(traceparent[53:55]) {
		return TraceContext{}, errors.New("trace-flags must be two lowercase hexadecimal characters")
	}

	var traceID [16]byte
	if _, err := hex.Decode(traceID[:], []byte(traceparent[3:35])); err != nil {
		return TraceContext{}, fmt.Errorf("decode trace-id: %w", err)
	}
	if allZero(traceID[:]) {
		return TraceContext{}, errors.New("trace-id must not be all zero")
	}

	var parentID [8]byte
	if _, err := hex.Decode(parentID[:], []byte(traceparent[36:52])); err != nil {
		return TraceContext{}, fmt.Errorf("decode parent-id: %w", err)
	}
	if allZero(parentID[:]) {
		return TraceContext{}, errors.New("parent-id must not be all zero")
	}

	flagsBytes, _ := hex.DecodeString(traceparent[53:55])
	return TraceContext{
		Version:  traceParentVersion,
		TraceID:  traceID,
		ParentID: parentID,
		Flags:    flagsBytes[0],
	}, nil
}

// NormalizeTraceParent is a lenient normalization helper for values obtained
// from loosely typed systems. It trims surrounding whitespace and lowercases
// hexadecimal fields before applying the strict version-00 validation.
func NormalizeTraceParent(traceparent string) (string, error) {
	trimmed := strings.TrimSpace(traceparent)
	if len(trimmed) != 55 {
		return "", fmt.Errorf("traceparent must be exactly 55 bytes after trimming, got %d", len(trimmed))
	}
	canonical := strings.ToLower(trimmed)
	if _, err := ParseTraceParent(canonical); err != nil {
		return "", err
	}
	return canonical, nil
}

// ParseTraceState parses a W3C tracestate header value. Member order is
// preserved, duplicate keys are rejected, and at most 32 members are allowed.
func ParseTraceState(tracestate string) ([]TraceStateMember, error) {
	if tracestate == "" {
		return nil, nil
	}
	parts := strings.Split(tracestate, ",")
	if len(parts) > maxTraceStateItems {
		return nil, fmt.Errorf("tracestate has %d members, maximum is %d", len(parts), maxTraceStateItems)
	}

	members := make([]TraceStateMember, 0, len(parts))
	seen := make(map[string]struct{}, len(parts))
	for i, part := range parts {
		member := strings.TrimSpace(part)
		if member == "" {
			return nil, fmt.Errorf("tracestate member %d is empty", i)
		}
		eq := strings.IndexByte(member, '=')
		if eq <= 0 || eq == len(member)-1 {
			return nil, fmt.Errorf("tracestate member %d must be key=value", i)
		}
		key, value := member[:eq], member[eq+1:]
		if err := validateTraceStateKey(key); err != nil {
			return nil, fmt.Errorf("tracestate member %d key: %w", i, err)
		}
		if err := validateTraceStateValue(value); err != nil {
			return nil, fmt.Errorf("tracestate member %d value: %w", i, err)
		}
		if _, ok := seen[key]; ok {
			return nil, fmt.Errorf("duplicate tracestate key %q", key)
		}
		seen[key] = struct{}{}
		members = append(members, TraceStateMember{Key: key, Value: value})
	}
	return members, nil
}

// ValidateTraceParent validates a traceparent and discards the parsed context.
func ValidateTraceParent(traceparent string) error {
	_, err := ParseTraceParent(traceparent)
	return err
}

// ValidateTraceState validates a tracestate header value.
func ValidateTraceState(tracestate string) error {
	_, err := ParseTraceState(tracestate)
	return err
}

// ParseTraceID validates and decodes a 16-byte trace-id. The input must be 32
// lowercase hexadecimal characters and must not be all zero.
func ParseTraceID(s string) ([16]byte, error) {
	var id [16]byte
	if len(s) != 32 {
		return id, fmt.Errorf("trace-id must be 32 hexadecimal characters, got %d", len(s))
	}
	if !isLowerHexString(s) {
		return id, errors.New("trace-id must be lowercase hexadecimal")
	}
	if _, err := hex.Decode(id[:], []byte(s)); err != nil {
		return id, err
	}
	if allZero(id[:]) {
		return id, errors.New("trace-id must not be all zero")
	}
	return id, nil
}

// ParseSpanID validates and decodes an 8-byte span-id. The input must be 16
// lowercase hexadecimal characters and must not be all zero.
func ParseSpanID(s string) ([8]byte, error) {
	var id [8]byte
	if len(s) != 16 {
		return id, fmt.Errorf("span-id must be 16 hexadecimal characters, got %d", len(s))
	}
	if !isLowerHexString(s) {
		return id, errors.New("span-id must be lowercase hexadecimal")
	}
	if _, err := hex.Decode(id[:], []byte(s)); err != nil {
		return id, err
	}
	if allZero(id[:]) {
		return id, errors.New("span-id must not be all zero")
	}
	return id, nil
}

func validateTraceStateKey(key string) error {
	if len(key) == 0 || len(key) > 256 {
		return fmt.Errorf("key length must be between 1 and 256, got %d", len(key))
	}
	if strings.Count(key, "@") > 1 {
		return errors.New("key may contain at most one '@'")
	}
	if at := strings.IndexByte(key, '@'); at >= 0 {
		tenant, system := key[:at], key[at+1:]
		if len(tenant) == 0 || len(tenant) > 241 {
			return errors.New("tenant-id length must be between 1 and 241")
		}
		if len(system) == 0 || len(system) > 256 {
			return errors.New("system-id length must be between 1 and 256")
		}
		if !isLowerAlpha(tenant[0]) && !isDigit(tenant[0]) {
			return errors.New("tenant-id must start with a lowercase letter or digit")
		}
		if !isLowerAlpha(system[0]) {
			return errors.New("system-id must start with a lowercase letter")
		}
		if !isTraceStateKeyTail(tenant) {
			return errors.New("tenant-id contains invalid characters")
		}
		if !isTraceStateKeyTail(system) {
			return errors.New("system-id contains invalid characters")
		}
		return nil
	}
	if !isLowerAlpha(key[0]) {
		return errors.New("simple key must start with a lowercase letter")
	}
	if !isTraceStateKeyTail(key) {
		return errors.New("key contains invalid characters")
	}
	return nil
}

func validateTraceStateValue(value string) error {
	if len(value) == 0 || len(value) > maxTraceStateValue {
		return fmt.Errorf("value length must be between 1 and %d, got %d", maxTraceStateValue, len(value))
	}
	if value[0] == ' ' || value[len(value)-1] == ' ' {
		return errors.New("value must not have leading or trailing spaces")
	}
	for i := 0; i < len(value); i++ {
		c := value[i]
		if c < 0x20 || c > 0x7e || c == ',' || c == '=' {
			return fmt.Errorf("value contains invalid byte 0x%02x at offset %d", c, i)
		}
	}
	return nil
}

func isTraceStateKeyTail(s string) bool {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !isLowerAlpha(c) && !isDigit(c) && c != '_' && c != '-' && c != '*' && c != '/' {
			return false
		}
	}
	return true
}

func isLowerAlpha(c byte) bool { return c >= 'a' && c <= 'z' }
func isDigit(c byte) bool      { return c >= '0' && c <= '9' }

func isLowerHexString(s string) bool {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
			return false
		}
	}
	return true
}

func allZero(b []byte) bool {
	return bytes.Equal(b, make([]byte, len(b)))
}
