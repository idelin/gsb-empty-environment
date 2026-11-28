package tailsampling

import (
	"encoding/hex"
	"time"
)

// TraceID is the 16-byte W3C Trace Context trace identifier.
type TraceID [16]byte

// SpanID is the 8-byte span identifier.
type SpanID [8]byte

// StatusCode mirrors the OpenTelemetry span status code enumeration.
type StatusCode int32

const (
	// StatusUnset means the span did not carry an explicit status.
	StatusUnset StatusCode = 0
	// StatusOK marks a successfully finished span.
	StatusOK StatusCode = 1
	// StatusError marks a failed span.
	StatusError StatusCode = 2
)

// String returns the OTel-style name of the status code.
func (c StatusCode) String() string {
	switch c {
	case StatusOK:
		return "OK"
	case StatusError:
		return "ERROR"
	default:
		return "UNSET"
	}
}

// Attrs holds span attributes as a string-keyed value map.
type Attrs map[string]any

// ParseTraceID decodes a 32-character hex trace id.
func ParseTraceID(s string) (TraceID, error) {
	var id TraceID
	raw, err := hex.DecodeString(s)
	if err != nil {
		return id, err
	}
	if len(raw) != len(id) {
		return id, errInvalidTraceID
	}
	copy(id[:], raw)
	return id, nil
}

// IsValid reports whether the trace id contains at least one non-zero byte.
func (id TraceID) IsValid() bool {
	for _, b := range id {
		if b != 0 {
			return true
		}
	}
	return false
}

// String renders the trace id as a 32-character hex string.
func (id TraceID) String() string {
	return hex.EncodeToString(id[:])
}

// Span is a minimal, dependency-free projection of an OpenTelemetry span.
type Span struct {
	TraceID      TraceID
	SpanID       SpanID
	ParentSpanID SpanID
	Name         string
	StartTime    time.Time
	EndTime      time.Time
	StatusCode   StatusCode
	Attributes   Attrs
}

// StringAttribute returns the string-valued attribute stored under key.
func (s *Span) StringAttribute(key string) (string, bool) {
	if s.Attributes == nil {
		return "", false
	}
	value, ok := s.Attributes[key]
	if !ok {
		return "", false
	}
	text, ok := value.(string)
	return text, ok
}

// Trace is the buffered view of one distributed trace while it is pending.
type Trace struct {
	ID        TraceID
	spans     []*Span
	firstSeen time.Time
	lastSeen  time.Time
}

func newTrace(id TraceID, first *Span, now time.Time) *Trace {
	return &Trace{
		ID:        id,
		spans:     []*Span{first},
		firstSeen: now,
		lastSeen:  now,
	}
}

func (t *Trace) add(span *Span, now time.Time) {
	t.spans = append(t.spans, span)
	t.lastSeen = now
}

// Spans returns a copy of the buffered spans of the trace.
func (t *Trace) Spans() []*Span {
	out := make([]*Span, len(t.spans))
	copy(out, t.spans)
	return out
}

// SpanCount returns the number of buffered spans.
func (t *Trace) SpanCount() int {
	return len(t.spans)
}

// FirstSeen returns the virtual time at which the first span arrived.
func (t *Trace) FirstSeen() time.Time {
	return t.firstSeen
}

// LastSeen returns the virtual time of the most recently received span.
func (t *Trace) LastSeen() time.Time {
	return t.lastSeen
}

// StartTime returns min(span.StartTime) across the whole trace.
func (t *Trace) StartTime() time.Time {
	start := t.spans[0].StartTime
	for _, span := range t.spans[1:] {
		if span.StartTime.Before(start) {
			start = span.StartTime
		}
	}
	return start
}

// EndTime returns max(span.EndTime) across the whole trace.
func (t *Trace) EndTime() time.Time {
	end := t.spans[0].EndTime
	for _, span := range t.spans[1:] {
		if span.EndTime.After(end) {
			end = span.EndTime
		}
	}
	return end
}

// Duration returns the whole-chain latency max(end) - min(start).
func (t *Trace) Duration() time.Duration {
	return t.EndTime().Sub(t.StartTime())
}

// HasStatusCode reports whether any span carries the given status code.
func (t *Trace) HasStatusCode(code StatusCode) bool {
	for _, span := range t.spans {
		if span.StatusCode == code {
			return true
		}
	}
	return false
}
