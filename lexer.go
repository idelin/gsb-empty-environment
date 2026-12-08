// Package lexer implements a bounded, streaming lexer for Jinja/Twig-style
// prompt templates.
//
// The lexer understands variable tags ({{ ... }}), statement tags
// ({% ... %}), comments ({# ... #}), whitespace-control markers ({{-,
// -}}, and so on), and verbatim raw blocks ({% raw %} ... {% endraw %}).
// It never needs to retain the whole template: text is emitted in bounded
// chunks, and a single unusually large tag is emitted as start/body/end
// parts instead of being accumulated without bound.
//
// All offsets in a Token are byte offsets into the original template and use
// the half-open interval [Start, End). This remains true even when the input
// arrives one byte at a time.
package lexer

import (
	"errors"
	"fmt"
	"io"
	"strings"
)

// Kind identifies a lexical token.
//
// Ordinary tags are normally returned as one whole token (TokenVariable,
// TokenBlock, or TokenComment). If a tag body exceeds the lexer's bounded
// lookahead, the tag is returned as a Start, zero or more Body chunks, and an
// End token. This keeps memory bounded without changing byte-for-byte input
// semantics.
type Kind int

const (
	TokenText Kind = iota
	TokenVariable
	TokenBlock
	TokenComment
	TokenVariableStart
	TokenVariableBody
	TokenVariableEnd
	TokenBlockStart
	TokenBlockBody
	TokenBlockEnd
	TokenCommentStart
	TokenCommentBody
	TokenCommentEnd
	TokenError
	TokenEOF
)

// Short aliases for callers that prefer a less repetitive spelling.
const (
	Text          = TokenText
	Variable      = TokenVariable
	Block         = TokenBlock
	Comment       = TokenComment
	VariableStart = TokenVariableStart
	VariableBody  = TokenVariableBody
	VariableEnd   = TokenVariableEnd
	BlockStart    = TokenBlockStart
	BlockBody     = TokenBlockBody
	BlockEnd      = TokenBlockEnd
	CommentStart  = TokenCommentStart
	CommentBody   = TokenCommentBody
	CommentEnd    = TokenCommentEnd
	Error         = TokenError
	EOF           = TokenEOF
)

// Common alternative names.
const (
	TokenData       = TokenText
	TokenExpr       = TokenVariable
	TokenStatement  = TokenBlock
	TokenStmt       = TokenBlock
	TokenExprStart  = TokenVariableStart
	TokenExprBody   = TokenVariableBody
	TokenExprEnd    = TokenVariableEnd
	TokenStmtStart  = TokenBlockStart
	TokenStmtBody   = TokenBlockBody
	TokenStmtEnd    = TokenBlockEnd
	TokenRawText    = TokenText
	TokenRawContent = TokenText
	TokenRaw        = TokenText
	KindRaw         = TokenText

	Data      = TokenText
	Expr      = TokenVariable
	Statement = TokenBlock
	Stmt      = TokenBlock
	RawText   = TokenText
	Raw       = TokenText
)

// Additional short names used by some template front ends.
const (
	TEXT      = TokenText
	EXPR      = TokenVariable
	STMT      = TokenBlock
	COMMENT   = TokenComment
	RAW_BLOCK = TokenText
)

func (k Kind) String() string {
	switch k {
	case TokenText:
		return "text"
	case TokenVariable:
		return "variable"
	case TokenBlock:
		return "block"
	case TokenComment:
		return "comment"
	case TokenVariableStart:
		return "variable_start"
	case TokenVariableBody:
		return "variable_body"
	case TokenVariableEnd:
		return "variable_end"
	case TokenBlockStart:
		return "block_start"
	case TokenBlockBody:
		return "block_body"
	case TokenBlockEnd:
		return "block_end"
	case TokenCommentStart:
		return "comment_start"
	case TokenCommentBody:
		return "comment_body"
	case TokenCommentEnd:
		return "comment_end"
	case TokenError:
		return "error"
	case TokenEOF:
		return "eof"
	default:
		return fmt.Sprintf("Kind(%d)", int(k))
	}
}

// TokenType is a compatibility alias for Kind.
type TokenType = Kind

// Token is one lexical unit. Text is always the exact source bytes covered by
// [Start, End). For text/raw-body tokens, Value is also the exact source text.
// For a whole tag, Value/Body contain the bytes between the delimiters with
// the whitespace-control markers removed. For a body chunk of an overlong tag,
// Text, Value, and Body are all the exact chunk bytes.
//
// TrimLeft and TrimRight describe the "-" whitespace-control markers on the
// tag. TrimStart is the absolute offset of the beginning of the preceding
// whitespace run when TrimLeft is true; it is -1 when there is nothing to
// trim. TrimEligible marks a pure trailing-whitespace text token that was
// necessarily emitted before the lexer could see a following left-trim tag.
// A renderer can use TrimStart (or TrimEligible) to remove that text if a left
// trim is subsequently seen. Whitespace runs of at most 8 KiB are held back
// and removed directly, so TrimEligible is only needed for unusually long
// whitespace runs.
type Token struct {
	Kind Kind
	// Type mirrors Kind for callers that use Type as the field name.
	Type Kind

	Start int
	End   int
	// Offset and Length are convenience aliases for Start and End-Start.
	Offset int
	Length int

	Text  string
	Value string
	Body  string
	Name  string

	StartOffset int
	EndOffset   int

	TrimLeft     bool
	TrimRight    bool
	TrimEligible bool
	TrimStart    int
	LeftTrim     bool
	RightTrim    bool

	Raw    bool
	Closed bool

	Line      int
	Column    int
	EndLine   int
	EndColumn int
}

// LexToken is a compatibility alias for Token.
type LexToken = Token

// Len returns the number of source bytes covered by the token.
func (t Token) Len() int {
	if t.End < t.Start {
		return 0
	}
	return t.End - t.Start
}

func (t Token) String() string {
	return fmt.Sprintf("%s[%d:%d]%q", t.Kind, t.Start, t.End, t.Text)
}

// Errors reported for incomplete or malformed input.
var (
	ErrUnexpectedEOF = errors.New("template lexer: unexpected end of input")
	ErrUnclosedTag   = errors.New("template lexer: unclosed tag")
	ErrUnclosedRaw   = errors.New("template lexer: missing endraw")
	ErrNeedInput     = errors.New("template lexer: no input available")
	ErrFinished      = errors.New("template lexer: lexer already finished")
)

// SyntaxError carries a source position alongside a lexing error.
type SyntaxError struct {
	Offset int
	Line   int
	Column int
	Msg    string
	Err    error
}

func (e *SyntaxError) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.Line > 0 {
		return fmt.Sprintf("template lexer: %s at line %d, column %d (byte %d)", e.Msg, e.Line, e.Column, e.Offset)
	}
	return fmt.Sprintf("template lexer: %s at byte %d", e.Msg, e.Offset)
}

func (e *SyntaxError) Unwrap() error { return e.Err }

// MaxPendingBytes is the maximum number of pending text bytes retained while
// waiting to see whether a left-trim marker follows. It is also the maximum
// lookahead used inside a whole tag before the tag is split into parts.
const MaxPendingBytes = 8192

const (
	textChunkSize = 4096
	// Leave room for the two-byte opening-delimiter candidate (or the
	// three-byte opening delimiter with a trim marker) and for the one byte
	// that may temporarily be appended before the limit check runs.
	maxPendingText = MaxPendingBytes - 4
	maxTagPending  = MaxPendingBytes - 4
)

// Lexer is a streaming template lexer. It can pull bytes from an io.Reader or
// be fed bytes with Feed/FeedByte. The emitted token stream and token spans are
// independent of how the input is divided into chunks.
type Lexer struct {
	src io.Reader

	queue []Token
	qhead int

	err      error
	finished bool

	pos  position
	mode lexMode

	skipWS  bool
	pending pendingText

	textCand      []byte
	textCandStart position

	tag tagState
	raw rawState
}

// TemplateLexer is a compatibility alias for Lexer.
type TemplateLexer = Lexer

// Scanner is a compatibility alias for Lexer.
type Scanner = Lexer

type position struct {
	offset int
	line   int
	column int
}

type lexMode uint8

const (
	modeText lexMode = iota
	modeTextCandidate
	modeTag
	modeRaw
)

// NewLexer creates a lexer. With no argument it is a push-mode lexer. With an
// io.Reader it is a pull-mode lexer. A string or []byte is tokenized
// immediately and the lexer is finished. Only the first source is used.
func NewLexer(src ...any) *Lexer {
	l := &Lexer{
		pos: position{line: 1, column: 1},
	}
	l.pending.wsRel = -1
	l.pending.wsStart = -1
	if len(src) > 0 {
		switch v := src[0].(type) {
		case nil:
		case io.Reader:
			l.src = v
		case string:
			_ = l.feedBytes([]byte(v))
			l.finishTokens()
		case []byte:
			_ = l.feedBytes(v)
			l.finishTokens()
		case *Lexer:
			if v != nil {
				*l = *v
			}
		}
	}
	return l
}

// New is an alias for NewLexer.
func New(src ...any) *Lexer { return NewLexer(src...) }

// NewTemplateLexer is an alias for NewLexer.
func NewTemplateLexer(src ...any) *Lexer { return NewLexer(src...) }

// NewScanner is an alias for NewLexer.
func NewScanner(src ...any) *Lexer { return NewLexer(src...) }

// NewLexerString creates a finished push-mode lexer whose input is s.
func NewLexerString(s string) *Lexer {
	l := NewLexer()
	_ = l.feedBytes([]byte(s))
	l.finishTokens()
	return l
}

// NewString is an alias for NewLexerString.
func NewString(s string) *Lexer { return NewLexerString(s) }

// Next returns the next token. At end of input it returns a TokenEOF with a nil
// error, and io.EOF on subsequent calls. For a push-mode lexer without a
// reader, Next only returns already-produced tokens; ErrNeedInput is returned
// when more input is required.
func (l *Lexer) Next() (Token, error) {
	if l.qhead < len(l.queue) {
		return l.pop(), nil
	}
	if l.finished {
		if l.err != nil {
			err := l.err
			l.err = nil
			return Token{}, err
		}
		return Token{}, io.EOF
	}
	if l.src == nil {
		if l.err != nil {
			err := l.err
			l.err = nil
			return Token{}, err
		}
		return Token{}, ErrNeedInput
	}

	var buf [4096]byte
	for {
		n, err := l.src.Read(buf[:])
		if n > 0 {
			ferr := l.feedBytes(buf[:n])
			if len(l.queue) > l.qhead {
				return l.pop(), ferr
			}
			if ferr != nil {
				l.finishTokens()
				if len(l.queue) > l.qhead {
					return l.pop(), ferr
				}
				return Token{}, ferr
			}
			continue
		}
		if err == io.EOF {
			l.finishTokens()
			if len(l.queue) > l.qhead {
				return l.pop(), nil
			}
			if l.err != nil {
				err = l.err
				l.err = nil
				return Token{}, err
			}
			return Token{}, io.EOF
		}
		if err != nil {
			l.err = err
			return Token{}, err
		}
	}
}

// NextToken is an alias for Next.
func (l *Lexer) NextToken() (Token, error) { return l.Next() }

// Read is an alias for Next.
func (l *Lexer) Read() (Token, error) { return l.Next() }

// Feed processes a chunk of input and returns all tokens that became available.
// It does not signal end of input; call Finish for that. Adjacent Feed calls
// are equivalent to one call with their concatenation.
func (l *Lexer) Feed(p []byte) ([]Token, error) {
	if l.finished {
		return nil, ErrFinished
	}
	err := l.feedBytes(p)
	return l.drain(), err
}

// FeedString is Feed for a string.
func (l *Lexer) FeedString(s string) ([]Token, error) {
	return l.Feed([]byte(s))
}

// FeedByte feeds one byte.
func (l *Lexer) FeedByte(b byte) ([]Token, error) {
	if l.finished {
		return nil, ErrFinished
	}
	if l.err != nil {
		return l.drain(), l.err
	}
	l.consume(b)
	return l.drain(), l.err
}

// Push is FeedByte for a single byte.
func (l *Lexer) Push(b byte) ([]Token, error) { return l.FeedByte(b) }

// Finish signals end of input, flushes pending text and the final EOF token,
// and returns any tokens not yet returned.
func (l *Lexer) Finish() ([]Token, error) {
	if !l.finished {
		l.finishTokens()
	}
	return l.drain(), l.takeErr()
}

// End is an alias for Finish.
func (l *Lexer) End() ([]Token, error) { return l.Finish() }

// Flush is an alias for Finish.
func (l *Lexer) Flush() ([]Token, error) { return l.Finish() }

// Close signals end of input. It is an alias for Finish; the token slice is
// returned so no data is lost.
func (l *Lexer) Close() ([]Token, error) { return l.Finish() }

func (l *Lexer) feedBytes(p []byte) error {
	if l.err != nil {
		return l.err
	}
	for _, b := range p {
		l.consume(b)
		if l.err != nil {
			break
		}
	}
	return l.err
}

func (l *Lexer) consume(b byte) {
	p := l.pos

	if l.skipWS {
		if isSpace(b) {
			l.advance(b)
			return
		}
		l.skipWS = false
	}

	switch l.mode {
	case modeText:
		l.textByte(b, p)
	case modeTextCandidate:
		l.textCandidateByte(b, p)
	case modeTag:
		l.tagByte(b, p)
	case modeRaw:
		l.rawByte(b, p)
	default:
		l.setErrorAt(p, "invalid lexer state", ErrUnexpectedEOF)
	}
	l.advance(b)
}

func (l *Lexer) advance(b byte) {
	l.pos.offset++
	if b == '\n' {
		l.pos.line++
		l.pos.column = 1
	} else {
		l.pos.column++
	}
}

func (l *Lexer) pop() Token {
	t := l.queue[l.qhead]
	l.qhead++
	if l.qhead == len(l.queue) {
		l.queue = l.queue[:0]
		l.qhead = 0
	} else if l.qhead > 1024 && l.qhead > len(l.queue)/2 {
		copy(l.queue, l.queue[l.qhead:])
		l.queue = l.queue[:len(l.queue)-l.qhead]
		l.qhead = 0
	}
	return t
}

func (l *Lexer) drain() []Token {
	if l.qhead >= len(l.queue) {
		return nil
	}
	out := append([]Token(nil), l.queue[l.qhead:]...)
	l.queue = l.queue[:0]
	l.qhead = 0
	return out
}

func (l *Lexer) takeErr() error {
	err := l.err
	l.err = nil
	return err
}

func (l *Lexer) appendToken(t Token) {
	t.Type = t.Kind
	t.Offset = t.Start
	t.Length = t.End - t.Start
	t.StartOffset = t.Start
	t.EndOffset = t.End
	t.LeftTrim = t.TrimLeft
	t.RightTrim = t.TrimRight
	if t.TrimStart == 0 && !t.TrimLeft {
		t.TrimStart = -1
	}
	l.queue = append(l.queue, t)
}

func (l *Lexer) emitEOF() {
	l.appendToken(Token{
		Kind:      TokenEOF,
		Start:     l.pos.offset,
		End:       l.pos.offset,
		Text:      "",
		Value:     "",
		TrimStart: -1,
		Line:      l.pos.line,
		Column:    l.pos.column,
		EndLine:   l.pos.line,
		EndColumn: l.pos.column,
	})
}

func (l *Lexer) setErrorAt(p position, msg string, cause error) {
	if l.err == nil {
		l.err = &SyntaxError{
			Offset: p.offset,
			Line:   p.line,
			Column: p.column,
			Msg:    msg,
			Err:    cause,
		}
	}
}

func nextPosition(p position, b byte) position {
	p.offset++
	if b == '\n' {
		p.line++
		p.column = 1
	} else {
		p.column++
	}
	return p
}

func isSpace(b byte) bool {
	switch b {
	case ' ', '\t', '\r', '\n', '\v', '\f':
		return true
	default:
		return false
	}
}

func blockName(body []byte) string {
	s := strings.TrimSpace(string(body))
	if s == "" {
		return ""
	}
	for i := 0; i < len(s); i++ {
		if isSpace(s[i]) {
			return s[:i]
		}
	}
	return s
}
