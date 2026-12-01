package tailsampling

import "time"

// StatusCode is the minimal span status subset used by the sampling policy.
type StatusCode int32

const (
	// StatusUnset means the span did not report a status.
	StatusUnset StatusCode = 0
	// StatusOK means the span reported success.
	StatusOK StatusCode = 1
	// StatusError means the span reported an error; such traces are mandatory
	// sampling candidates.
	StatusError StatusCode = 2
)

// Span is the trace span envelope consumed by the engine. It mirrors the
// useful subset of an OpenTelemetry span without importing any external SDK.
//
// Attribute maps are deep-copied on ingest, so the caller may reuse or mutate
// its maps after Ingest returns without affecting engine state.
type Span struct {
	TraceID      string
	SpanID       string
	ParentSpanID string
	Name         string
	StartTime    time.Time
	EndTime      time.Time
	Status       StatusCode
	Attributes   map[string]any
}

// Duration returns the span duration. A missing or inverted time range yields 0.
func (s *Span) Duration() time.Duration {
	if s == nil || s.StartTime.IsZero() || s.EndTime.IsZero() {
		return 0
	}
	d := s.EndTime.Sub(s.StartTime)
	if d < 0 {
		return 0
	}
	return d
}

const (
	// spanBaseBytes is a conservative fixed overhead for one Span value plus
	// its attribute map bookkeeping when estimating retained memory.
	spanBaseBytes int64 = 160
	// traceOverheadBytes covers the traceState struct, its span slice backing
	// array headroom, the container/list element and the map entry.
	traceOverheadBytes int64 = 256
)

// SpanByteSize returns a deterministic conservative estimate of the memory
// retained by a span and its attributes. It feeds the MaxMemoryBytes hard cap.
func SpanByteSize(s *Span) int64 {
	if s == nil {
		return spanBaseBytes
	}
	n := spanBaseBytes
	n += int64(len(s.TraceID) + len(s.SpanID) + len(s.ParentSpanID) + len(s.Name))
	n += 48 // StartTime + EndTime: time.Time is 24 bytes on amd64/arm64
	for key, value := range s.Attributes {
		n += int64(len(key)) + attributeValueBytes(value) + 24 // map entry + bucket share
	}
	return n
}

func attributeValueBytes(v any) int64 {
	switch x := v.(type) {
	case nil:
		return 0
	case string:
		return int64(len(x)) + 16
	case []byte:
		return int64(len(x)) + 16
	case bool:
		return 16
	case int:
		return 16
	case int8:
		return 8
	case int16:
		return 8
	case int32:
		return 12
	case int64:
		return 16
	case uint:
		return 16
	case uint8:
		return 8
	case uint16:
		return 8
	case uint32:
		return 12
	case uint64:
		return 16
	case float32:
		return 12
	case float64:
		return 16
	case time.Duration:
		return 16
	case []string:
		n := int64(24 + 16*len(x))
		for _, item := range x {
			n += int64(len(item))
		}
		return n
	case []any:
		n := int64(24 + 16*len(x))
		for _, item := range x {
			n += attributeValueBytes(item)
		}
		return n
	case map[string]string:
		n := int64(48 + 16*len(x))
		for key, val := range x {
			n += int64(len(key) + len(val))
		}
		return n
	case map[string]any:
		n := int64(48 + 16*len(x))
		for key, val := range x {
			n += int64(len(key)) + attributeValueBytes(val)
		}
		return n
	default:
		return 32
	}
}

// cloneSpan returns an independent copy of in with a copied attribute tree.
func cloneSpan(in Span) *Span {
	out := in
	out.Attributes = cloneAttributes(in.Attributes)
	return &out
}

func cloneAttributes(in map[string]any) map[string]any {
	if in == nil {
		return nil
	}
	out := make(map[string]any, len(in))
	for key, value := range in {
		out[key] = cloneAttributeValue(value)
	}
	return out
}

func cloneAttributeValue(v any) any {
	switch x := v.(type) {
	case map[string]any:
		return cloneAttributes(x)
	case []any:
		out := make([]any, len(x))
		for i, item := range x {
			out[i] = cloneAttributeValue(item)
		}
		return out
	case map[string]string:
		out := make(map[string]string, len(x))
		for key, val := range x {
			out[key] = val
		}
		return out
	case []string:
		out := make([]string, len(x))
		copy(out, x)
		return out
	default:
		// Scalars and other immutable values are safe to share.
		return v
	}
}
