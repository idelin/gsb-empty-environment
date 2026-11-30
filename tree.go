package tailsampling

import (
	"sort"
)

// SpanCount returns the number of spans currently assembled.
func (t *Trace) SpanCount() int {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	return len(t.spans)
}

// Span returns a deep copy of a span by id.
func (t *Trace) Span(spanID string) (Span, bool) {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	span, ok := t.spans[spanID]
	if !ok {
		return Span{}, false
	}
	return span.Clone(), true
}

// Spans returns deep copies of all spans in first-arrival order.
func (t *Trace) Spans() []Span {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	return t.spanCopiesLocked()
}

// SpansByCorrectedStart returns spans ordered by corrected start time, with
// span-id as a deterministic tie breaker.
func (t *Trace) SpansByCorrectedStart() []Span {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	spans := t.spanCopiesLocked()
	sort.SliceStable(spans, func(i, j int) bool {
		if spans[i].CorrectedStartTime != spans[j].CorrectedStartTime {
			return spans[i].CorrectedStartTime < spans[j].CorrectedStartTime
		}
		return spans[i].SpanID < spans[j].SpanID
	})
	return spans
}

func (t *Trace) spanCopiesLocked() []Span {
	spans := make([]Span, 0, len(t.order))
	for _, id := range t.order {
		spans = append(spans, t.spans[id].Clone())
	}
	return spans
}

// Diagnostics returns the cycle/orphan events followed by diagnostics from the
// latest topology and clock-correction pass.
func (t *Trace) Diagnostics() []Diagnostic {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	out := make([]Diagnostic, 0, len(t.eventDiagnostics)+len(t.currentDiagnostics))
	out = append(out, t.eventDiagnostics...)
	out = append(out, t.currentDiagnostics...)
	return out
}

// PendingOrphans returns span-ids whose parent has not arrived yet. These
// subtrees are held in the trace and are attached automatically when the
// missing parent later arrives.
func (t *Trace) PendingOrphans() []string {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	var ids []string
	for _, id := range t.order {
		if t.spans[id].Orphan {
			ids = append(ids, id)
		}
	}
	return ids
}

// RootSpans returns spans with no effective parent. Cycle-detached spans count
// as roots; spans whose parent has not arrived are reported separately as
// orphans by PendingOrphans.
func (t *Trace) RootSpans() []Span {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	var roots []Span
	for _, id := range t.order {
		span := t.spans[id]
		if span.ParentSpanID == "" {
			roots = append(roots, span.Clone())
		}
	}
	return roots
}

// RootSpan returns the representative root span. If several roots exist, the
// earliest corrected start wins, then span-id. It returns false when no root is
// present (for example, a trace consisting only of orphaned spans).
func (t *Trace) RootSpan() (Span, bool) {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	var best *Span
	for _, id := range t.order {
		span := t.spans[id]
		if span.ParentSpanID != "" || span.Orphan {
			continue
		}
		if best == nil ||
			span.CorrectedStartTime < best.CorrectedStartTime ||
			(span.CorrectedStartTime == best.CorrectedStartTime && span.SpanID < best.SpanID) {
			best = span
		}
	}
	if best == nil {
		return Span{}, false
	}
	return best.Clone(), true
}

// CorrectedBounds returns the end-to-end trace interval using corrected
// timestamps.
func (t *Trace) CorrectedBounds() (start, end int64, ok bool) {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	if len(t.spans) == 0 {
		return 0, 0, false
	}
	first := true
	for _, id := range t.order {
		span := t.spans[id]
		if first {
			start, end = span.CorrectedStartTime, span.CorrectedEndTime
			first = false
			continue
		}
		if span.CorrectedStartTime < start {
			start = span.CorrectedStartTime
		}
		if span.CorrectedEndTime > end {
			end = span.CorrectedEndTime
		}
	}
	return start, end, true
}

// EndToEndDuration returns the corrected whole-trace span in nanoseconds.
func (t *Trace) EndToEndDuration() int64 {
	start, end, ok := t.CorrectedBounds()
	if !ok {
		return 0
	}
	return end - start
}

// RootDuration returns the corrected duration of the representative root span.
func (t *Trace) RootDuration() (int64, bool) {
	root, ok := t.RootSpan()
	if !ok {
		return 0, false
	}
	return root.CorrectedEndTime - root.CorrectedStartTime, true
}

// HasError reports whether any span has ERROR status.
func (t *Trace) HasError() bool {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	for _, id := range t.order {
		if t.spans[id].Status.IsError() {
			return true
		}
	}
	return false
}

// DomainOffsets returns a copy of the clock-domain translations used by the
// latest correction pass.
func (t *Trace) DomainOffsets() map[string]int64 {
	t.mutex.RLock()
	defer t.mutex.RUnlock()
	out := make(map[string]int64, len(t.domainOffsets))
	for domain, offset := range t.domainOffsets {
		out[domain] = offset
	}
	return out
}
