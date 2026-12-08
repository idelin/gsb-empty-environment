package jsonstream

import (
	"errors"
	"fmt"
)

// StringHandler receives one complete decoded UTF-8 rune increment.
//
// path and delta are borrowed slices owned by the Extractor and are valid
// only for the duration of the call. A handler that needs to retain them must
// copy the bytes. Invocation granularity is one decoded rune, so callback
// sequences are independent of the Feed chunk boundaries.
type StringHandler func(path []byte, delta []byte)

// ScalarHandler receives a completed JSON scalar. Number values are normally
// float64; a number outside float64 range is delivered as json.Number to avoid
// losing precision or rejecting valid JSON.
type ScalarHandler func(path []byte, value any)

type routeKind uint8

const (
	routeString routeKind = iota
	routeScalar
)

type route struct {
	path     *Path
	kind     routeKind
	onString StringHandler
	onScalar ScalarHandler
}

// Extractor is an incremental JSON path extraction state machine.
//
// An Extractor is intended for use from a single goroutine: register routes
// first, then call Feed with successive byte chunks and Close at end of stream.
// Reset reuses all retained buffers for another document.
type Extractor struct {
	routes []*route

	offset int64
	line   int
	column int

	state parserState
	stack []frame
	path  []PathSegment

	// pathBuffer contains the canonical concrete path for path. Segment
	// KeyStart offsets refer into this buffer. It is reused and resliced.
	pathBuffer []byte

	str    stringDecoder
	active []*route
	keySeg PathSegment

	number      []byte
	numPhase    numberPhase
	literal     [5]byte
	literalN    int
	literalKind literalKind

	parseErr *ParseError
	closed   bool
}

// New creates an Extractor with bounded initial working buffers.
func New() *Extractor {
	e := &Extractor{
		line:   1,
		column: 1,
		state:  stRoot,
	}
	e.pathBuffer = make([]byte, 0, 128)
	e.pathBuffer = append(e.pathBuffer, '$')
	e.stack = make([]frame, 0, 16)
	e.path = make([]PathSegment, 0, 16)
	e.active = make([]*route, 0, 8)
	return e
}

// OnString registers a streaming callback for string values matching expr.
func (e *Extractor) OnString(expr string, handler StringHandler) error {
	return e.addRoute(expr, routeString, handler, nil)
}

// OnScalar registers a callback for completed non-string scalar values matching
// expr.
func (e *Extractor) OnScalar(expr string, handler ScalarHandler) error {
	return e.addRoute(expr, routeScalar, nil, handler)
}

// RegisterString is an alias for OnString.
func (e *Extractor) RegisterString(expr string, handler StringHandler) error {
	return e.OnString(expr, handler)
}

// RegisterScalar is an alias for OnScalar.
func (e *Extractor) RegisterScalar(expr string, handler ScalarHandler) error {
	return e.OnScalar(expr, handler)
}

func (e *Extractor) addRoute(expr string, kind routeKind, onString StringHandler, onScalar ScalarHandler) error {
	if kind == routeString && onString == nil {
		return errors.New("jsonstream: string handler must not be nil")
	}
	if kind == routeScalar && onScalar == nil {
		return errors.New("jsonstream: scalar handler must not be nil")
	}
	compiled, err := ParsePath(expr)
	if err != nil {
		return err
	}
	e.routes = append(e.routes, &route{
		path:     compiled,
		kind:     kind,
		onString: onString,
		onScalar: onScalar,
	})
	return nil
}

// Feed consumes one arbitrary byte chunk and advances the state machine.
// It processes every byte exactly once and never rescans a previous prefix.
func (e *Extractor) Feed(data []byte) error {
	if e.parseErr != nil {
		return e.parseErr
	}
	if e.closed {
		return ErrClosed
	}

	baseOffset := e.offset
	for i, b := range data {
		offset := baseOffset + int64(i)
		if err := e.step(b, offset, e.line, e.column); err != nil {
			return err
		}
		if b == '\n' {
			e.line++
			e.column = 1
		} else {
			e.column++
		}
	}
	e.offset += int64(len(data))
	return nil
}

// Close finishes the document and verifies that the root value ended cleanly.
// It is idempotent after a successful close.
func (e *Extractor) Close() error {
	if e.parseErr != nil {
		return e.parseErr
	}
	if e.closed {
		return nil
	}
	e.closed = true

	if e.state == stNumber {
		if !numberPhaseComplete(e.numPhase) {
			return e.fail(e.offset, e.line, e.column, "unexpected end in number")
		}
		if err := e.completeNumber(); err != nil {
			return err
		}
	}

	if e.state == stString {
		return e.closeStringAtEOF()
	}
	if e.state == stLiteral && e.literalN < len(literalKeyword(e.literalKind)) {
		return e.fail(e.offset, e.line, e.column, "unexpected end in literal")
	}
	if e.state != stDone {
		return e.fail(e.offset, e.line, e.column, "unexpected end of JSON document")
	}
	return nil
}

// Reset clears parse state while preserving registered routes and reusable
// buffers. It allows one Extractor to process another document without
// reallocating steady-state working storage.
func (e *Extractor) Reset() {
	e.offset = 0
	e.line = 1
	e.column = 1
	e.state = stRoot
	e.stack = e.stack[:0]
	e.path = e.path[:0]
	e.pathBuffer = e.pathBuffer[:0]
	e.pathBuffer = append(e.pathBuffer, '$')
	e.str = stringDecoder{}
	e.active = e.active[:0]
	e.keySeg = PathSegment{}
	e.number = e.number[:0]
	e.numPhase = numStart
	e.literal = [5]byte{}
	e.literalN = 0
	e.literalKind = literalNone
	e.parseErr = nil
	e.closed = false
}

// Offset returns the number of bytes consumed from the logical stream.
func (e *Extractor) Offset() int64 {
	return e.offset
}

func (e *Extractor) fail(offset int64, line, column int, format string, args ...any) error {
	parseErr := &ParseError{
		Offset: offset,
		Line:   line,
		Column: column,
		Reason: fmt.Sprintf(format, args...),
	}
	e.parseErr = parseErr
	return parseErr
}

func isJSONSpace(b byte) bool {
	switch b {
	case ' ', '\t', '\n', '\r':
		return true
	default:
		return false
	}
}
