package indentlex

// ErrorCode classifies a lexical error.
type ErrorCode uint8

const (
	ErrorNone ErrorCode = iota
	ErrorMixedIndent
	ErrorInconsistentIndent
	ErrorIndentTooDeep
	ErrorBracketMismatch
	ErrorBrokenBracket
	ErrorUnterminatedString
	ErrorBackpressure
	ErrorFinished
)

const (
	ErrMixedIndent        = ErrorMixedIndent
	ErrInconsistentIndent = ErrorInconsistentIndent
	ErrIndentTooDeep      = ErrorIndentTooDeep
	ErrBracketMismatch    = ErrorBracketMismatch
	ErrBrokenBracket      = ErrorBrokenBracket
	ErrUnterminatedString = ErrorUnterminatedString
	ErrBackpressure       = ErrorBackpressure
	ErrFinished           = ErrorFinished
)

// String returns a stable name for an error code.
func (c ErrorCode) String() string {
	switch c {
	case ErrorMixedIndent:
		return "mixed indentation"
	case ErrorInconsistentIndent:
		return "inconsistent indentation"
	case ErrorIndentTooDeep:
		return "indentation nesting exceeded"
	case ErrorBracketMismatch:
		return "bracket mismatch"
	case ErrorBrokenBracket:
		return "unclosed bracket"
	case ErrorUnterminatedString:
		return "unterminated string"
	case ErrorBackpressure:
		return "input backpressure"
	case ErrorFinished:
		return "finished"
	default:
		return "no error"
	}
}

// Error lets an ErrorCode be used as a sentinel with errors.Is.
func (c ErrorCode) Error() string { return c.String() }

// LexError is a positioned lexical error. Offset is the absolute byte offset
// at which the error was detected.
type LexError struct {
	Code   ErrorCode
	Offset int
	Line   int
	Column int
	Msg    string
}

func (e *LexError) Error() string {
	if e == nil {
		return "<nil>"
	}
	return e.Msg
}

// Is supports errors.Is(err, code) and errors.Is(err, otherLexError).
func (e *LexError) Is(target error) bool {
	switch t := target.(type) {
	case ErrorCode:
		return e.Code == t
	case *LexError:
		return e.Code == t.Code
	default:
		return false
	}
}

// Err returns the first lexical or sink error. A nil result means that no
// error has occurred so far.
func (l *Lexer) Err() error {
	if l == nil {
		return nil
	}
	return l.err
}
