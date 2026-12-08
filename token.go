package indentlex

// Kind identifies the lexical category of an event.
type Kind uint8

// TokenKind is an alias for Kind.
type TokenKind = Kind

const (
	// Invalid is the zero value and is never emitted.
	Invalid Kind = iota
	// Indent is emitted once when a logical line establishes a deeper
	// indentation level. Its span covers the leading indentation bytes.
	Indent
	// Dedent is emitted for every indentation level closed by a logical
	// line. Dedent spans are zero-width at the beginning of the line.
	Dedent
	// Newline is a logical newline. Blank lines, comment-only lines,
	// bracketed continuations and backslash continuations do not emit one.
	Newline
	// Identifier is an identifier or keyword.
	Identifier
	// Literal is a numeric or quoted-string literal. String prefixes are
	// included in the literal span.
	Literal
	// Operator is a single punctuation or operator byte.
	Operator
	// Comment is reserved for hosts that choose to retain comments. The
	// default lexer skips them so comment-only lines never affect layout.
	Comment
)

const (
	KindInvalid    = Invalid
	KindIndent     = Indent
	KindDedent     = Dedent
	KindNewline    = Newline
	KindIdentifier = Identifier
	KindLiteral    = Literal
	KindOperator   = Operator
	KindComment    = Comment

	TokenInvalid    = Invalid
	TokenIndent     = Indent
	TokenDedent     = Dedent
	TokenNewline    = Newline
	TokenIdentifier = Identifier
	TokenLiteral    = Literal
	TokenOperator   = Operator
	TokenComment    = Comment
)

// String returns a stable, human-readable name for a token kind.
func (k Kind) String() string {
	switch k {
	case Indent:
		return "indent"
	case Dedent:
		return "dedent"
	case Newline:
		return "newline"
	case Identifier:
		return "identifier"
	case Literal:
		return "literal"
	case Operator:
		return "operator"
	case Comment:
		return "comment"
	default:
		return "invalid"
	}
}

// Token is a lexical event.
//
// Start and End are absolute, half-open byte offsets into the complete input
// stream. Line and Column are the one-based start position; EndLine and
// EndColumn are the one-based exclusive end position. Columns count bytes from
// the beginning of the physical line.
//
// Newline tokens span the complete newline sequence ("\n", "\r", or "\r\n").
// Dedent tokens are zero-width. At end of input, a synthetic zero-width
// Newline may be emitted for a final logical line that did not end with a
// physical newline.
type Token struct {
	Kind Kind

	Start int
	End   int

	Line      int
	Column    int
	EndLine   int
	EndColumn int
}

// Type returns the token kind. It is an alias that makes the value convenient
// to use from scanners that use the conventional "Type" name.
func (t Token) Type() Kind { return t.Kind }

// Event is an alias for Token.
type Event = Token
