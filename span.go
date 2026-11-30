package tailsampling

import (
	"fmt"
	"strings"
	"sync"
)

// SpanStatus is the normalized status of a span.
type SpanStatus string

const (
	StatusUnset SpanStatus = "UNSET"
	StatusOK    SpanStatus = "OK"
	StatusError SpanStatus = "ERROR"
)

// NormalizeSpanStatus accepts common OpenTelemetry status spellings and maps
// them to the compact statuses used by the sampler. Unknown values are
// upper-cased and preserved so callers do not lose information.
func NormalizeSpanStatus(status string) SpanStatus {
	switch strings.ToUpper(strings.TrimSpace(status)) {
	case "", "UNSET", "STATUS_CODE_UNSET":
		return StatusUnset
	case "OK", "STATUS_CODE_OK":
		return StatusOK
	case "ERROR", "STATUS_CODE_ERROR", "ERR":
		return StatusError
	default:
		return SpanStatus(strings.ToUpper(strings.TrimSpace(status)))
	}
}

// IsError reports whether the status represents an error.
func (s SpanStatus) IsError() bool {
	return s == StatusError
}

// SpanKind identifies RPC roles. Only KindClient and KindServer are needed for
// clock-pair constraints; other values are accepted and preserved.
type SpanKind string

const (
	KindInternal SpanKind = "internal"
	KindClient   SpanKind = "client"
	KindServer   SpanKind = "server"
	KindProducer SpanKind = "producer"
	KindConsumer SpanKind = "consumer"
)

// NormalizeSpanKind lowercases known OpenTelemetry span-kind spellings.
func NormalizeSpanKind(kind string) SpanKind {
	normalized := strings.ToLower(strings.TrimSpace(kind))
	switch normalized {
	case "", "internal", "span_kind_internal":
		return KindInternal
	case "client", "span_kind_client":
		return KindClient
	case "server", "span_kind_server":
		return KindServer
	case "producer", "span_kind_producer":
		return KindProducer
	case "consumer", "span_kind_consumer":
		return KindConsumer
	default:
		return SpanKind(normalized)
	}
}

// Span is the input and output representation of an observed span.
//
// StartTime and EndTime are raw timestamps in Unix nanoseconds, exactly as
// reported by the originating host. CorrectedStartTime and CorrectedEndTime are
// derived from the trace's clock-domain correction and must be used for
// sampling decisions. ClockOffset is the translation applied to the span's
// clock domain.
//
// When a malformed parent reference would close a cycle, ParentSpanID is
// cleared, CycleDetected is set, and BrokenParentSpanID records the rejected
// reference. Orphan reports that the effective parent has not arrived yet.
type Span struct {
	TraceID      string
	SpanID       string
	ParentSpanID string
	Name         string

	StartTime int64
	EndTime   int64
	Status    SpanStatus
	Kind      SpanKind

	Attributes         map[string]string
	ClockDomain        string
	RPCID              string
	BrokenParentSpanID string

	CorrectedStartTime int64
	CorrectedEndTime   int64
	ClockOffset        int64

	CycleDetected bool
	Orphan        bool
}

// Clone returns a deep copy of the span.
func (s Span) Clone() Span {
	out := s
	if s.Attributes != nil {
		out.Attributes = make(map[string]string, len(s.Attributes))
		for key, value := range s.Attributes {
			out.Attributes[key] = value
		}
	}
	return out
}

// Duration returns the raw span duration in nanoseconds.
func (s Span) Duration() int64 {
	return s.EndTime - s.StartTime
}

// CorrectedDuration returns the corrected span duration. Clock shifting does
// not change a span's duration unless the input was malformed.
func (s Span) CorrectedDuration() int64 {
	return s.CorrectedEndTime - s.CorrectedStartTime
}

// DiagnosticSeverity classifies diagnostics for pipeline logging.
type DiagnosticSeverity string

const (
	SeverityInfo    DiagnosticSeverity = "info"
	SeverityWarning DiagnosticSeverity = "warning"
	SeverityError   DiagnosticSeverity = "error"
)

// Diagnostic codes emitted by the trace assembler and clock corrector.
const (
	DiagnosticCycle               = "cycle"
	DiagnosticOrphanAttached      = "orphan_attached"
	DiagnosticOrphanPending       = "orphan_pending"
	DiagnosticClockSkewCorrected  = "clock_skew_corrected"
	DiagnosticClockSkewInfeasible = "clock_skew_infeasible"
	DiagnosticContainmentViolated = "containment_violation"
	DiagnosticRPCInfeasible       = "rpc_pair_infeasible"
	DiagnosticRPCAmbiguous        = "rpc_pair_ambiguous"
	DiagnosticInvalidInterval     = "invalid_interval"
)

// Diagnostic is a structured assembly or correction warning.
type Diagnostic struct {
	Code         string
	Severity     DiagnosticSeverity
	TraceID      string
	SpanID       string
	ParentSpanID string
	Message      string
}

// Trace is a mutable, out-of-order span tree for one trace-id.
//
// The zero value is not usable. Construct one with NewTrace. Callers that share
// a Trace across goroutines must provide their own synchronization; Engine and
// Assembler do so internally.
type Trace struct {
	TraceID string

	spans map[string]*Span
	order []string

	eventDiagnostics   []Diagnostic
	currentDiagnostics []Diagnostic
	knownOrphans       map[string]bool
	rootDomains        map[string]bool
	domainOffsets      map[string]int64

	mutex sync.RWMutex
}

// NewTrace creates an empty trace.
func NewTrace(traceID string) *Trace {
	return &Trace{
		TraceID:       traceID,
		spans:         make(map[string]*Span),
		knownOrphans:  make(map[string]bool),
		rootDomains:   make(map[string]bool),
		domainOffsets: make(map[string]int64),
	}
}

// AddSpan inserts a span with its observed timestamps and rebuilds the
// topology, cycle diagnostics, and clock-domain correction.
//
// Duplicate span-ids are rejected. A span whose parent reference closes a cycle
// is detached from that parent rather than causing recursive walks to loop.
func (t *Trace) AddSpan(span Span) error {
	t.mutex.Lock()
	defer t.mutex.Unlock()
	return t.addSpanLocked(span)
}

func (t *Trace) addSpanLocked(span Span) error {
	if span.TraceID == "" {
		span.TraceID = t.TraceID
	}
	if t.TraceID == "" {
		t.TraceID = span.TraceID
	}
	if span.TraceID != t.TraceID {
		return fmt.Errorf("span trace-id %q does not match trace %q", span.TraceID, t.TraceID)
	}
	span.SpanID = strings.TrimSpace(span.SpanID)
	if span.SpanID == "" {
		return fmt.Errorf("span-id must not be empty")
	}
	if _, exists := t.spans[span.SpanID]; exists {
		return fmt.Errorf("duplicate span-id %q", span.SpanID)
	}

	span.ParentSpanID = strings.TrimSpace(span.ParentSpanID)
	span.Status = NormalizeSpanStatus(string(span.Status))
	span.Kind = NormalizeSpanKind(string(span.Kind))
	span = span.Clone()
	span.CorrectedStartTime = span.StartTime
	span.CorrectedEndTime = span.EndTime

	if span.EndTime < span.StartTime {
		t.eventDiagnostics = append(t.eventDiagnostics, Diagnostic{
			Code:         DiagnosticInvalidInterval,
			Severity:     SeverityWarning,
			TraceID:      t.TraceID,
			SpanID:       span.SpanID,
			ParentSpanID: span.ParentSpanID,
			Message:      "span end time precedes its start time; raw values were preserved",
		})
	}

	requestedParent := span.ParentSpanID
	t.spans[span.SpanID] = &span
	t.order = append(t.order, span.SpanID)

	s := t.spans[span.SpanID]
	if s.ParentSpanID == s.SpanID || t.parentChainReaches(s.SpanID, s.SpanID) {
		t.breakParentEdgeLocked(s, requestedParent)
	}

	t.resolveLocked()
	return nil
}

func (t *Trace) breakParentEdgeLocked(span *Span, requestedParent string) {
	if span.CycleDetected {
		return
	}
	span.CycleDetected = true
	span.BrokenParentSpanID = requestedParent
	span.ParentSpanID = ""
	t.eventDiagnostics = append(t.eventDiagnostics, Diagnostic{
		Code:         DiagnosticCycle,
		Severity:     SeverityWarning,
		TraceID:      t.TraceID,
		SpanID:       span.SpanID,
		ParentSpanID: requestedParent,
		Message:      fmt.Sprintf("parent reference %q closes a cycle; the illegal edge was detached", requestedParent),
	})
}

// parentChainReaches walks the parent chain from start and reports whether it
// reaches target. Walking is bounded by the number of known spans, so even a
// corrupted graph cannot cause an infinite loop.
func (t *Trace) parentChainReaches(start, target string) bool {
	current := start
	for steps := 0; steps <= len(t.spans); steps++ {
		if current == "" {
			return false
		}
		parentSpan, ok := t.spans[current]
		if !ok {
			return false
		}
		current = parentSpan.ParentSpanID
		if current == target {
			return true
		}
	}
	return true
}

func (t *Trace) resolveLocked() {
	t.currentDiagnostics = t.currentDiagnostics[:0]
	t.updateOrphansLocked()
	t.correctClocksLocked()
}

func (t *Trace) updateOrphansLocked() {
	current := make(map[string]bool)
	for _, id := range t.order {
		span := t.spans[id]
		span.Orphan = false
		if span.ParentSpanID == "" {
			continue
		}
		if _, ok := t.spans[span.ParentSpanID]; ok {
			continue
		}
		span.Orphan = true
		current[span.SpanID] = true
		t.currentDiagnostics = append(t.currentDiagnostics, Diagnostic{
			Code:         DiagnosticOrphanPending,
			Severity:     SeverityInfo,
			TraceID:      t.TraceID,
			SpanID:       span.SpanID,
			ParentSpanID: span.ParentSpanID,
			Message:      "span subtree is pending until its parent span arrives",
		})
	}

	for _, id := range t.order {
		span := t.spans[id]
		if span.ParentSpanID == "" || current[span.SpanID] {
			continue
		}
		if t.knownOrphans[span.SpanID] {
			t.eventDiagnostics = append(t.eventDiagnostics, Diagnostic{
				Code:         DiagnosticOrphanAttached,
				Severity:     SeverityInfo,
				TraceID:      t.TraceID,
				SpanID:       span.SpanID,
				ParentSpanID: span.ParentSpanID,
				Message:      "previously pending orphan subtree was attached to its parent",
			})
		}
	}
	t.knownOrphans = current
}

// AddSpan assembles a span under its trace-id, creating the trace if needed.
func (a *Assembler) AddSpan(span Span) (*Trace, error) {
	a.mutex.Lock()
	defer a.mutex.Unlock()

	trace := a.traces[span.TraceID]
	if trace == nil {
		if a.maxTraces > 0 {
			for len(a.traces) >= a.maxTraces {
				a.evictOldestLocked()
			}
		}
		trace = NewTrace(span.TraceID)
		a.traces[span.TraceID] = trace
		a.order = append(a.order, span.TraceID)
	}
	if err := trace.AddSpan(span); err != nil {
		return nil, err
	}
	return trace, nil
}

// Assembler is a convenience map from trace-id to Trace. It is safe for
// concurrent use. A positive maxTraces evicts the oldest trace on overflow;
// zero means unbounded.
type Assembler struct {
	mutex     sync.Mutex
	traces    map[string]*Trace
	order     []string
	maxTraces int
}

// NewAssembler creates an assembler. maxTraces <= 0 disables automatic
// eviction. Tail-sampling pipelines normally use Engine instead, because Engine
// makes a sampling decision before evicting.
func NewAssembler(maxTraces int) *Assembler {
	return &Assembler{
		traces:    make(map[string]*Trace),
		maxTraces: maxTraces,
	}
}

// Get returns an assembled trace.
func (a *Assembler) Get(traceID string) (*Trace, bool) {
	a.mutex.Lock()
	defer a.mutex.Unlock()
	trace, ok := a.traces[traceID]
	return trace, ok
}

// Remove drops a trace from the assembler.
func (a *Assembler) Remove(traceID string) bool {
	a.mutex.Lock()
	defer a.mutex.Unlock()
	if _, ok := a.traces[traceID]; !ok {
		return false
	}
	delete(a.traces, traceID)
	a.compactOrderLocked()
	return true
}

// Len returns the number of assembled traces.
func (a *Assembler) Len() int {
	a.mutex.Lock()
	defer a.mutex.Unlock()
	return len(a.traces)
}

func (a *Assembler) evictOldestLocked() {
	for len(a.order) > 0 {
		traceID := a.order[0]
		a.order = a.order[1:]
		if _, ok := a.traces[traceID]; ok {
			delete(a.traces, traceID)
			return
		}
	}
}

func (a *Assembler) compactOrderLocked() {
	if len(a.order) <= len(a.traces)*2 {
		return
	}
	kept := make([]string, 0, len(a.traces))
	for _, traceID := range a.order {
		if _, ok := a.traces[traceID]; ok {
			kept = append(kept, traceID)
		}
	}
	a.order = kept
}
