package kdl

import "fmt"

// Position is a byte-accurate source position.
//
// Offset is the zero-based byte offset. Line is one-based and counts KDL
// line boundaries. Column is the one-based byte column; RuneColumn is the
// one-based Unicode code-point column for conveniently inspecting UTF-8.
type Position struct {
	Offset     int `json:"offset"`
	Line       int `json:"line"`
	Column     int `json:"column"`
	RuneColumn int `json:"runeColumn"`
}

func (p Position) String() string {
	return fmt.Sprintf("%d:%d", p.Line, p.Column)
}

// ParseError describes the first byte at which a streaming parser detected an
// invalid construct. Start is populated for constructs whose opening delimiter
// is useful context, such as an unterminated comment or string.
type ParseError struct {
	Position Position `json:"position"`
	Start    Position `json:"start,omitempty"`
	Kind     string   `json:"kind"`
	Message  string   `json:"message"`
}

func (e *ParseError) Error() string {
	if e == nil {
		return "kdl parse error"
	}
	if e.Position.Offset >= 0 {
		return fmt.Sprintf("kdl parse error at %s (byte %d): %s",
			e.Position, e.Position.Offset, e.Message)
	}
	return "kdl parse error: " + e.Message
}

func newParseError(at Position, kind, message string) *ParseError {
	return &ParseError{Position: at, Kind: kind, Message: message}
}

func newParseErrorSpan(at, start Position, kind, message string) *ParseError {
	return &ParseError{Position: at, Start: start, Kind: kind, Message: message}
}
