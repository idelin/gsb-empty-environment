package openmetrics

import (
	"errors"
	"fmt"
)

// DefaultMaxLineBytes is the default hard limit for one physical text line.
// The limit counts line bytes excluding the LF terminator (and the optional
// CR before CRLF normalization is still part of the accumulated line).
const DefaultMaxLineBytes = 16 * 1024

// Label is one decoded label pair.
type Label struct {
	Name  string
	Value string
}

// Sample is one decoded OpenMetrics sample.
type Sample struct {
	Name         string
	Labels       []Label
	Value        float64
	HasTimestamp bool
	Timestamp    float64
	Exemplar     *Exemplar
	FamilyType   string
	LineNumber   int64
	StartOffset  int64
	EndOffset    int64
}

// LabelValue returns the first decoded value for name.
func (s Sample) LabelValue(name string) (string, bool) {
	for _, label := range s.Labels {
		if label.Name == name {
			return label.Value, true
		}
	}
	return "", false
}

// Exemplar is the optional # {labels} value [timestamp] suffix of a sample.
type Exemplar struct {
	Labels       []Label
	Value        float64
	HasTimestamp bool
	Timestamp    float64
}

// LabelValue returns the first decoded value for name.
func (e Exemplar) LabelValue(name string) (string, bool) {
	for _, label := range e.Labels {
		if label.Name == name {
			return label.Value, true
		}
	}
	return "", false
}

// MetadataKind identifies a non-sample exposition line.
type MetadataKind int

const (
	MetadataUnknown MetadataKind = iota
	MetadataType
	MetadataHelp
	MetadataUnit
	MetadataEOF
)

// String returns the canonical directive name.
func (k MetadataKind) String() string {
	switch k {
	case MetadataType:
		return "TYPE"
	case MetadataHelp:
		return "HELP"
	case MetadataUnit:
		return "UNIT"
	case MetadataEOF:
		return "EOF"
	default:
		return "UNKNOWN"
	}
}

// Metadata contains a decoded TYPE, HELP, UNIT, or EOF declaration.
type Metadata struct {
	Kind        MetadataKind
	Family      string
	Type        string
	Text        string
	LineNumber  int64
	StartOffset int64
	EndOffset   int64
	Offset      int64
}

// ErrorKind classifies a rejected physical line.
type ErrorKind string

const (
	ErrorLineTooLong       ErrorKind = "line_too_long"
	ErrorInvalidLine       ErrorKind = "invalid_line"
	ErrorInvalidDirective  ErrorKind = "invalid_directive"
	ErrorInvalidMetricName ErrorKind = "invalid_metric_name"
	ErrorInvalidLabelSet   ErrorKind = "invalid_label_set"
	ErrorDuplicateLabel    ErrorKind = "duplicate_label_key"
	ErrorInvalidNumber     ErrorKind = "invalid_number"
	ErrorInvalidTimestamp  ErrorKind = "invalid_timestamp"
	ErrorTypeConflict      ErrorKind = "type_conflict"
)

// Sentinel errors allow callers to classify diagnostics with errors.Is.
var (
	ErrLineTooLong       = errors.New("openmetrics: line exceeds configured length limit")
	ErrInvalidLine       = errors.New("openmetrics: invalid exposition line")
	ErrInvalidDirective  = errors.New("openmetrics: invalid metadata directive")
	ErrInvalidMetricName = errors.New("openmetrics: invalid metric name")
	ErrInvalidLabelSet   = errors.New("openmetrics: invalid label set")
	ErrDuplicateLabelKey = errors.New("openmetrics: duplicate label key")
	ErrInvalidNumber     = errors.New("openmetrics: invalid sample number")
	ErrInvalidTimestamp  = errors.New("openmetrics: invalid timestamp")
	ErrTypeConflict      = errors.New("openmetrics: conflicting metric family type")
)

// LineError describes one rejected physical line and its stream offsets.
//
// StartOffset is inclusive. EndOffset is exclusive and includes the line
// terminator when one was present. Offset is the global position of the
// detected problem; Column is the one-based column within the logical line.
type LineError struct {
	Kind        ErrorKind
	LineNumber  int64
	StartOffset int64
	EndOffset   int64
	Offset      int64
	Column      int
	Message     string
	Err         error
}

func (e LineError) Error() string {
	return fmt.Sprintf("openmetrics line %d [%d,%d): %s", e.LineNumber, e.StartOffset, e.EndOffset, e.Message)
}

// Unwrap returns the classified sentinel error.
func (e LineError) Unwrap() error {
	return e.Err
}

// Result is the set of events produced by one Feed or Finish call, or by
// ParseBytes for an entire document.
type Result struct {
	Samples  []Sample
	Metadata []Metadata
	Errors   []LineError
}

func makeLineError(kind ErrorKind, sentinel error, lineNumber, start, end int64, local int, format string, args ...any) LineError {
	message := fmt.Sprintf(format, args...)
	return LineError{
		Kind:        kind,
		LineNumber:  lineNumber,
		StartOffset: start,
		EndOffset:   end,
		Offset:      start + int64(local),
		Column:      local + 1,
		Message:     message,
		Err:         fmt.Errorf("%w: %s", sentinel, message),
	}
}
