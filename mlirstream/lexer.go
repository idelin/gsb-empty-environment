// Package mlirstream is a dependency-free streaming lexer and structural event
// state machine for MLIR-style generic assembly text.
//
// Input may arrive one byte at a time or in arbitrarily sized chunks; the
// machine keeps all state internally and never retains the full input or a
// full dense tensor payload. All retained working memory is fixed-size and the
// total resident footprint stays under 64 KiB (see ResidentBytes). Events are
// dispatched the moment their structural boundary is reached, each carrying an
// exact half-open byte range with 1-based line and column positions.
//
// The first malformed byte aborts parsing: Write and Close return an *Error
// pinpointing the offset, line and column, and no further input is accepted.
//
// Event Text and Payload slices alias internal buffers and remain valid only
// for the duration of the Handler call; handlers that retain data must copy it.
package mlirstream

import "unsafe"

// Bounded capacity parameters. The fixed resident footprint of a Lexer stays
// below 64 KiB regardless of input size; an input that needs more nesting depth
// or token length fails fast instead of growing memory.
const (
	maxNesting   = 128
	maxTokenSize = 16 * 1024
	denseBufSize = 4 * 1024
)

// Lexer modes. The machine is byte oriented: every mode consumes exactly one
// byte per Write byte, so fragmentation cannot change its behaviour.
const (
	mDefault uint8 = iota
	mLineComment
	mString
	mStringEscape
	mDenseString
	mDenseEscape
	mEscHex1
	mEscHex2
	mSlash
)

// Frame classes.
const (
	fRoot uint8 = iota
	fRegion
	fDict
	fPending
	fParen
	fSquare
	fAngle
)

// Region operation sub-states.
const (
	subNone   uint8 = iota // no active op
	subActive              // collecting an op header / operands
	subBody                // inside the op's body region
)

// Frame flags.
const (
	ffDense    = 1 << 0 // angle frame belonging to dense<...>
	ffCand     = 1 << 1 // candidate attribute value token pending
	ffKeyAwait = 1 << 2 // '=' expected after an attribute key
	ffSigSeen  = 1 << 4 // signature parens of the active op have closed
	ffType     = 1 << 5 // tokens after a ':' are type syntax
)

type frame struct {
	open     Pos
	keyStart Pos
	class    uint8
	flags    uint8
	sub      uint8
	attrSeen bool
	keyLen   int
	sigParen bool
	owner    int
	dictOf   int
	bodyOpen bool
}

// Lexer is the streaming state machine. A zero value is not usable; create one
// with New. A Lexer is not safe for concurrent use and is driven by a single
// goroutine.
type Lexer struct {
	h       Handler
	failErr *Error

	mode uint8

	frames   [maxNesting]frame
	tokBuf   [maxTokenSize]byte
	denseBuf [denseBufSize]byte
	depth    int

	tokLen     int
	tokStart   Pos
	tokOn      bool
	denseLen   int
	nibble     byte
	hasNibble  bool
	denseValue bool
	strStart   Pos
	chunkStart Pos
	escDense   bool
	escVal     byte
	blockOn    bool
	blockStart Pos

	off  int
	line int
	col  int

	failed bool
	closed bool
}

// New creates a Lexer dispatching to h.
func New(h Handler) *Lexer {
	if h == nil {
		panic("mlirstream: nil handler")
	}
	l := &Lexer{h: h, line: 1, col: 1}
	l.frames[0] = frame{class: fRoot, open: l.curPos()}
	l.depth = 1
	return l
}

// Reset returns the machine to its initial state so the storage can be reused
// for a new independent stream without allocation.
func (l *Lexer) Reset() {
	h := l.h
	*l = Lexer{h: h, line: 1, col: 1}
	l.frames[0] = frame{class: fRoot, open: l.curPos()}
	l.depth = 1
}

// Write implements io.Writer: it feeds every byte into the state machine. The
// returned count is len(p) unless parsing has already aborted.
func (l *Lexer) Write(p []byte) (int, error) {
	if l.failed || l.closed {
		return 0, l.fail(ErrClosed, l.curPos(), errClosed)
	}
	for i := 0; i < len(p); i++ {
		if err := l.step(p[i]); err != nil {
			return i, err
		}
	}
	return len(p), nil
}

// Close signals end of input. It reports unclosed regions, delimiters or
// strings as an *Error. A closed Lexer rejects further Write calls.
func (l *Lexer) Close() error {
	if l.failed {
		return l.currentErr()
	}
	l.closed = true
	switch l.mode {
	case mString, mDenseString, mStringEscape, mDenseEscape:
		return l.fail(ErrUnclosedDelimiter, l.curPos(), errUnclosedDelimiter)
	}
	if l.tokOn {
		if err := l.finishToken(); err != nil {
			return err
		}
	}
	if l.blockOn {
		return l.fail(ErrBlockLabel, l.curPos(), errBlockLabel)
	}
	var firstDelim *frame
	for i := 1; i < l.depth; i++ {
		f := &l.frames[i]
		if f.class == fRegion {
			return l.fail(ErrUnclosedRegion, f.open, errUnclosedRegion)
		}
		if firstDelim == nil {
			firstDelim = f
		}
	}
	if firstDelim != nil {
		return l.fail(ErrUnclosedDelimiter, firstDelim.open, errUnclosedDelimiter)
	}
	return nil
}

// ResidentBytes reports the fixed retained footprint of the machine in bytes.
// It never exceeds 64 KiB and does not count handler-side copies.
func (l *Lexer) ResidentBytes() int {
	return int(unsafe.Sizeof(Lexer{}))
}

func (l *Lexer) curPos() Pos {
	return Pos{Offset: l.off, Line: l.line, Column: l.col}
}

func (l *Lexer) top() *frame { return &l.frames[l.depth-1] }

func (l *Lexer) emit(k EventKind, r Range, text, payload []byte) error {
	if err := l.h.Handle(Event{Kind: k, Range: r, Text: text, Payload: payload}); err != nil {
		return l.fail(ErrHandler, r.End, err)
	}
	return nil
}

func (l *Lexer) fail(k ErrorKind, p Pos, cause error) error {
	if !l.failed {
		l.failed = true
		l.failErr = &Error{Kind: k, Pos: p, Err: cause}
	}
	return l.failErr
}

func (l *Lexer) currentErr() error { return l.failErr }

func (l *Lexer) push(f frame) error {
	if l.depth >= maxNesting {
		return l.fail(ErrNestingLimit, f.open, errNestingLimit)
	}
	l.frames[l.depth] = f
	l.depth++
	return nil
}

func (l *Lexer) pop() frame {
	f := l.frames[l.depth-1]
	l.depth--
	return f
}

// step consumes exactly one byte; pos is the position of that byte.
func (l *Lexer) step(b byte) error {
	pos := l.curPos()
	l.off++
	if b == '\n' {
		l.line++
		l.col = 1
	} else {
		l.col++
	}

	switch l.mode {
	case mLineComment:
		if b == '\n' {
			l.mode = mDefault
		}
		return nil
	case mString:
		return l.scanString(b, pos, false)
	case mDenseString:
		return l.scanString(b, pos, true)
	case mStringEscape:
		return l.scanEscape(b, pos, false)
	case mDenseEscape:
		return l.scanEscape(b, pos, true)
	case mEscHex1:
		return l.scanEscHex(b, pos, true)
	case mEscHex2:
		return l.scanEscHex(b, pos, false)
	case mSlash:
		l.mode = mDefault
		if b == '/' {
			l.mode = mLineComment
			return nil
		}
		return l.fail(ErrIllegalIdent, pos, errIllegalIdent)
	}
	return l.scanDefault(b, pos)
}

func (l *Lexer) rangeAt(p Pos) Range { return Range{Start: p, End: l.curPos()} }

func (p Pos) plus(n int) Pos {
	return Pos{Offset: p.Offset + n, Line: p.Line, Column: p.Column + n}
}
