package mlirstream

import "errors"

// ErrorKind classifies every fatal condition reported by the lexer.
type ErrorKind int

const (
	// ErrNone is the zero value and never appears in a reported error.
	ErrNone ErrorKind = iota
	// ErrUnclosedRegion: end of input reached while a region frame is open.
	ErrUnclosedRegion
	// ErrUnclosedDelimiter: end of input reached inside (), [], <> or a string.
	ErrUnclosedDelimiter
	// ErrMismatchedDelimiter: a closing delimiter does not match the open one.
	ErrMismatchedDelimiter
	// ErrOddHex: a dense tensor hex payload contains an odd number of nibbles.
	ErrOddHex
	// ErrBadEscape: a string literal contains an invalid escape sequence.
	ErrBadEscape
	// ErrIllegalIdent: a byte cannot start or continue any legal token.
	ErrIllegalIdent
	// ErrNestingLimit: the fixed-capacity nesting stack is exhausted.
	ErrNestingLimit
	// ErrTokenLimit: the bounded token/line working buffer is exhausted.
	ErrTokenLimit
	// ErrBlockLabel: a block label is not followed by its required ':'.
	ErrBlockLabel
	// ErrHandler: the user supplied Handler returned an error.
	ErrHandler
	// ErrClosed: Write was called after Close.
	ErrClosed
)

// Error is the only concrete error type returned by the lexer. It carries the
// ErrorKind, the exact 1-based source position where parsing stopped and the
// wrapped cause when one exists.
type Error struct {
	Kind ErrorKind
	Pos  Pos
	Err  error
}

func (e *Error) Error() string {
	return "mlirstream: " + e.detail() + " at offset " + itoa(e.Pos.Offset) +
		" (line " + itoa(e.Pos.Line) + ", column " + itoa(e.Pos.Column) + ")"
}

func (e *Error) detail() string {
	if e.Err != nil {
		return e.Err.Error()
	}
	return kindMessage(e.Kind)
}

// Unwrap exposes the wrapped handler error.
func (e *Error) Unwrap() error { return e.Err }

var (
	errUnclosedRegion    = errors.New("unclosed region")
	errUnclosedDelimiter = errors.New("unclosed delimiter or string literal")
	errMismatched        = errors.New("mismatched delimiter")
	errOddHex            = errors.New("odd number of hex nibbles in dense payload")
	errBadEscape         = errors.New("illegal escape sequence")
	errIllegalIdent      = errors.New("illegal identifier or stray byte")
	errNestingLimit      = errors.New("nesting depth limit exceeded")
	errTokenLimit        = errors.New("working buffer limit exceeded")
	errBlockLabel        = errors.New("block label missing ':'")
	errClosed            = errors.New("lexer is closed")
)

func kindMessage(k ErrorKind) string { return "parse error" }

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}
