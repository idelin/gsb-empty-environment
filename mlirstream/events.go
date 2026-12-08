package mlirstream

// Pos is a 1-based source position. Offset is the zero-based byte offset.
// Line starts at 1 and advances on '\n'. Column starts at 1 and counts bytes
// from the start of the current line (a tab or multibyte UTF-8 byte counts as
// one column step per byte).
type Pos struct {
	Offset int
	Line   int
	Column int
}

// Range is a half-open byte interval [Start, End) with positions at both ends.
type Range struct {
	Start Pos
	End   Pos
}

// EventKind enumerates the structural events emitted while streaming input.
type EventKind int

const (
	// EvRegionOpen is emitted when a region's opening '{' is consumed.
	EvRegionOpen EventKind = iota + 1
	// EvRegionClose is emitted when the matching '}' is consumed.
	EvRegionClose
	// EvBlockEntry marks a basic block label (the colon position closes the
	// event range; the label itself starts the range).
	EvBlockEntry
	// EvOpHeader is emitted once an operation name is recognised, spanning the
	// full header from the first SSA result (or the op name) to the name end.
	EvOpHeader
	// EvAttrKey is emitted for every key of an attribute dictionary.
	EvAttrKey
	// EvAttrValue is emitted for scalar terminal attribute values.
	EvAttrValue
	// EvDenseStart marks the opening '<' of a dense<...> tensor attribute.
	EvDenseStart
	// EvDenseBytes carries one bounded chunk of a decoded hex payload. The
	// Payload slice aliases internal scratch memory and is only valid until
	// the handler returns; copy it when retention is required.
	EvDenseBytes
	// EvDenseEnd marks the closing '>' of a dense<...> tensor attribute.
	EvDenseEnd
)

// Event is a single structural dispatch.
//
// Text, when non-empty, points into the Lexer's bounded working buffer and is
// only valid for the duration of the handler call. Payload points into the
// fixed dense decode buffer with the same aliasing contract.
type Event struct {
	Kind    EventKind
	Range   Range
	Text    []byte
	Payload []byte
}

// Handler receives lexer events. Returning a non-nil error aborts parsing
// immediately; the error is wrapped with ErrHandler and the current position.
type Handler interface {
	Handle(ev Event) error
}

// HandlerFunc adapts a plain function to the Handler interface.
type HandlerFunc func(ev Event) error

// Handle implements Handler.
func (f HandlerFunc) Handle(ev Event) error { return f(ev) }
