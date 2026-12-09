package sparql

import (
	"errors"
	"fmt"
)

// ErrorKind identifies the first class of lexical or structural failure.
type ErrorKind string

const (
	// ErrInvalidUTF8 means a raw byte sequence is not valid UTF-8.
	ErrInvalidUTF8 ErrorKind = "invalid-utf8"
	// ErrInvalidEscape covers malformed \u/\U escapes and invalid string ECHARs.
	ErrInvalidEscape ErrorKind = "invalid-escape"
	// ErrInvalidIRI covers forbidden characters in an IRI reference.
	ErrInvalidIRI ErrorKind = "invalid-iri"
	// ErrUnterminatedLiteral means a quoted literal reached end of input.
	ErrUnterminatedLiteral ErrorKind = "unterminated-literal"
	// ErrUnterminatedIRI means an IRI reference reached end of input.
	ErrUnterminatedIRI ErrorKind = "unterminated-iri"
	// ErrUnknownPrefix means a prefixed name uses an undeclared prefix.
	ErrUnknownPrefix ErrorKind = "unknown-prefix"
	// ErrUnbalanced means a closing delimiter has no matching opener.
	ErrUnbalanced ErrorKind = "unbalanced-delimiter"
	// ErrSyntax is a generic SPARQL grammar mismatch.
	ErrSyntax ErrorKind = "syntax-mismatch"
	// ErrHandler wraps an error returned by an event handler.
	ErrHandler ErrorKind = "handler-error"
)

// ParseError is returned when the incremental parser encounters input that
// cannot be safely interpreted. Every ParseError carries the earliest byte
// implicated by the failure.
type ParseError struct {
	Kind    ErrorKind `json:"kind"`
	Pos     Position  `json:"position"`
	End     Position  `json:"end"`
	Message string    `json:"message"`
}

func (e *ParseError) Error() string {
	if e == nil {
		return "sparql: parse error"
	}
	return fmt.Sprintf("sparql: %s at %s: %s", e.Kind, e.Pos, e.Message)
}

// AsParseError reports whether err is a *ParseError.
func AsParseError(err error) (*ParseError, bool) {
	var target *ParseError
	if errors.As(err, &target) {
		return target, true
	}
	return nil, false
}

func parseError(kind ErrorKind, pos Position, end Position, format string, args ...any) *ParseError {
	return &ParseError{
		Kind:    kind,
		Pos:     pos,
		End:     end,
		Message: fmt.Sprintf(format, args...),
	}
}
