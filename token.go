package sqlguard

import (
	"fmt"
	"strings"
)

// TokenKind is the syntactic category assigned by the lexer.
type TokenKind string

const (
	TokenIdentifier  TokenKind = "identifier"
	TokenKeyword     TokenKind = "keyword"
	TokenString      TokenKind = "string"
	TokenNumber      TokenKind = "number"
	TokenPlaceholder TokenKind = "placeholder"
	TokenOperator    TokenKind = "operator"
	TokenPunctuation TokenKind = "punctuation"
	TokenComment     TokenKind = "comment"
	TokenSemicolon   TokenKind = "semicolon"
)

// Token is a normalized SQL token. Text is the exact input slice. Value is the
// dialect-normalized semantic value: keywords are upper-case, unquoted
// identifiers are lower-case, and string values are unescaped.
type Token struct {
	Kind  TokenKind `json:"kind"`
	Text  string    `json:"text"`
	Value string    `json:"value"`
	Start int       `json:"start"`
	End   int       `json:"end"`

	// Quoted is true for a quoted identifier. It makes quoted and unquoted
	// identifiers structurally distinguishable.
	Quoted bool `json:"quoted,omitempty"`

	// Prefix records a literal prefix such as E, U&, X, B, N, or a MySQL
	// character set introducer. It is empty for unprefixed literals.
	Prefix string `json:"prefix,omitempty"`

	// FromConditionalComment is true when the token was made active by a
	// MySQL /*!version ... */ conditional comment.
	FromConditionalComment bool `json:"from_conditional_comment,omitempty"`
}

// IsLiteral reports whether the token is a single SQL value literal that may
// replace one template placeholder.
func (t Token) IsLiteral() bool {
	switch t.Kind {
	case TokenString, TokenNumber:
		return true
	case TokenKeyword:
		switch strings.ToUpper(t.Value) {
		case "NULL", "TRUE", "FALSE", "UNKNOWN":
			return true
		}
	}
	return false
}

// Canonical returns a stable representation used for structural comparisons.
func (t Token) Canonical() string {
	switch t.Kind {
	case TokenIdentifier:
		if t.Quoted {
			return "identifier(quoted):" + t.Value
		}
		return "identifier:" + t.Value
	case TokenKeyword:
		return "keyword:" + strings.ToUpper(t.Value)
	case TokenString:
		return "string:" + t.Value
	case TokenNumber:
		return "number:" + t.Value
	case TokenPlaceholder:
		return "placeholder"
	case TokenOperator:
		return "operator:" + t.Value
	case TokenPunctuation:
		return "punctuation:" + t.Value
	case TokenComment:
		return "comment:" + t.Value
	case TokenSemicolon:
		return "semicolon"
	default:
		return fmt.Sprintf("%s:%s", t.Kind, t.Value)
	}
}

func (t Token) sameStructure(other Token) bool {
	if t.Kind != other.Kind {
		return false
	}
	switch t.Kind {
	case TokenIdentifier:
		return t.Quoted == other.Quoted && t.Value == other.Value
	case TokenKeyword:
		return strings.EqualFold(t.Value, other.Value)
	case TokenOperator, TokenPunctuation:
		return t.Value == other.Value
	case TokenString:
		return strings.EqualFold(t.Prefix, other.Prefix) && t.Value == other.Value
	case TokenNumber:
		return t.Value == other.Value
	case TokenPlaceholder, TokenSemicolon:
		return true
	default:
		return t.Value == other.Value
	}
}

// LexError describes a malformed or unsupported lexical construct.
type LexError struct {
	Offset  int
	Message string
}

func (e *LexError) Error() string {
	return fmt.Sprintf("sqlguard: lex error at byte %d: %s", e.Offset, e.Message)
}

// SyntaxError describes a structural error found by the subset parser.
type SyntaxError struct {
	Offset  int
	Message string
}

func (e *SyntaxError) Error() string {
	return fmt.Sprintf("sqlguard: syntax error at byte %d: %s", e.Offset, e.Message)
}
