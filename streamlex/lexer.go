package streamlex

const (
	stLine       lexState = iota // top level, at the first column of a physical line
	stGap                        // top-level inter-token whitespace/gap
	stWord                       // top-level bare word (key/name/value)
	stAfterIdent                 // decide block label vs attribute after an identifier
	stGapHdr                     // gap inside a block header (between name/labels)
	stLabelWord                  // bare block label word
	stTopValue                   // top-level value/bracket region
	stLineComment
	stBlockComment
	stBlockCommentStar
	stSlashPending  // saw '/'
	stHashHandled   // '#' line comment is entered directly; kept for symmetry
	stString        // double quoted string body
	stStringDollar  // saw '$' inside string
	stPctPending    // saw '%' inside template body
	stDblDollar     // saw '$$' inside template body
	stDblPct        // saw '%%' inside template body
	stEscape        // saw '\' inside string
	stEscHex        // \x, collecting hex digits
	stEscU          // \u, collecting hex digits
	stEscBigU       // \U, collecting hex digits
	stEscSurrogate  // high surrogate decoded, expecting \u low surrogate
	stHeredocOpener // after <<, reading optional '-'
	stHeredocMarker // reading the heredoc marker identifier
	stHeredocBody   // heredoc body
	stExprHead      // first tokens of a ${...}/%{...} head
	stExprHeadTilde // saw '~' at a directive head
	stExprGap       // inside an expression, between tokens
	stExprTilde     // saw '~' at an expression close
)

// Lexer is the streaming lexer/state machine. A zero Lexer is not usable;
// create one with [New]. The type is large but fully self-contained: it never
// holds the complete input and performs no heap allocation while streaming.
type Lexer struct {
	sink    Sink
	state   lexState
	off     int
	line    int
	col     int
	lineOff int // byte offset where the current physical line starts

	// top-level structural bookkeeping
	topVal     bool // stGap/stTopValue are inside an attribute value
	headerOpen bool // a block/attribute header is being resolved
	nameBuf    [nameBufSize]byte
	nameLen    int
	nameBegin  Pos
	indent     int  // leading indentation measured on the current line
	indented   bool // the current line's indentation has been measured
	brackets   [maxBlocks]byte
	bracketCnt int

	// block stack
	blocks          [maxBlocks]blockEntry
	blockCnt        int
	labels          [maxLabels]labelEntry
	labelCnt        int
	labelBuf        [labelBufSize]byte
	labelLen        int
	labelEntryStart int

	// recursive template stack
	frames [maxContexts]frame
	frameN int

	// directive matching stack
	dirStack [maxDirectives]Directive
	dirCnt   int

	// single-line / single-token work buffer
	work    [workBufSize]byte
	workLen int

	// comment bookkeeping
	commentBegin     Pos
	commentResume    lexState
	commentResumeSet bool
	blockCommentStar bool // block comment: previous byte was '*'

	// escape bookkeeping
	escBegin            Pos  // position of the leading backslash
	escNib              int  // digits collected
	escNeed             int  // digits required
	escValue            rune // accumulated value
	escKind             lexState
	surrPos             Pos // position of the high surrogate's backslash
	surrValue           rune
	pendingLowSurrogate bool

	// heredoc opener bookkeeping
	heredocIndent    bool            // <<- form
	heredocCandidate bool            // current buffered line may be a closing marker
	lineBuf          [16 * 1024]byte // heredoc single-line scratch
	lineLen          int

	// expression/directive bookkeeping
	kw1          [16]byte
	kw1Len       int
	kw2          [16]byte
	kw2Len       int
	hasKw2       bool
	headSep      bool
	startEmitted bool

	pendingCR bool

	// value-word flag: stWord belongs to an attribute value
	wordIsValue bool
	wordBegin   Pos

	err  *Error
	done bool
}

// New creates a Lexer that dispatches events to sink.
func New(sink Sink) *Lexer {
	l := &Lexer{line: 1, col: 1}
	l.sink = sink
	l.state = stLine
	return l
}

// Reset returns the lexer to its initial state, keeping the sink. All internal
// buffers and stacks are cleared without freeing them.
func (l *Lexer) Reset() {
	sink := l.sink
	*l = Lexer{line: 1, col: 1}
	l.sink = sink
}

// Write feeds a chunk of the configuration stream. It returns the number of
// bytes consumed (always len(p) unless an error occurred) and the first error.
// After an error the lexer is stopped; further calls return the same error.
func (l *Lexer) Write(p []byte) (int, error) {
	if l.err != nil {
		return 0, l.err
	}
	if l.done {
		return 0, l.fail(l.curPos(), "write after end of input")
	}
	for i := 0; i < len(p); i++ {
		l.step(p[i])
		if l.err != nil {
			return i + 1, l.err
		}
	}
	return len(p), nil
}

// End signals that the whole stream has been delivered and validates that all
// delimiters, blocks and directives are closed.
func (l *Lexer) End() error {
	if l.err != nil {
		return l.err
	}
	l.done = true
	return l.eof()
}

// curPos returns the position of the byte currently being consumed.
func (l *Lexer) curPos() Pos {
	return Pos{Offset: l.off, Line: l.line, Column: l.col}
}

// prevPos returns the position immediately before the cursor.
func (l *Lexer) prevPos() Pos {
	if l.off == 0 {
		return Pos{}
	}
	return Pos{Offset: l.off - 1, Line: l.line, Column: l.col - 1}
}

// advance records one input byte and moves the position counters.
func (l *Lexer) advance(c byte) {
	l.off++
	switch c {
	case '\n':
		l.line++
		l.col = 1
		l.lineOff = l.off
	case '\r':
		// carriage returns are normalized by callers; keep counters sane
	default:
		l.col++
	}
}

// fail stops the machine and builds the terminal error.
func (l *Lexer) fail(p Pos, msg string) error {
	l.err = &Error{Msg: msg, Pos: p}
	l.state = stLine
	return l.err
}

func (l *Lexer) top() *frame {
	return &l.frames[l.frameN-1]
}

func (l *Lexer) pushFrame(k frameKind, open Pos, resume lexState) *frame {
	if l.frameN >= maxContexts {
		l.fail(open, "template nesting too deep")
		return nil
	}
	f := &l.frames[l.frameN]
	*f = frame{kind: k, openPos: open, resume: resume, atLineStart: true}
	l.frameN++
	return f
}

func (l *Lexer) popFrame() *frame {
	l.frameN--
	return &l.frames[l.frameN]
}

// appendWork appends one byte to the work buffer.
func (l *Lexer) appendWork(c byte) bool {
	if l.workLen >= workBufSize {
		l.fail(l.curPos(), "token longer than internal work buffer")
		return false
	}
	l.work[l.workLen] = c
	l.workLen++
	return true
}

// beginSegment marks the start of a literal segment on a frame.
func (l *Lexer) beginSegment(f *frame, p Pos) {
	if !f.segOpen {
		f.segOpen = true
		f.segStart = p
	}
}

// flushSegment emits the accumulated literal segment of a frame and resets
// the work buffer. end is the exclusive end position of the segment.
func (l *Lexer) flushSegment(f *frame, end Pos) {
	if !f.segOpen {
		return
	}
	text := l.work[:l.workLen]
	l.emit(Event{
		Kind:  EvLiteral,
		Begin: f.segStart,
		End:   end,
		Text:  text,
	})
	l.workLen = 0
	f.segOpen = false
}

// emit dispatches an event unless the machine has already failed.
func (l *Lexer) emit(ev Event) {
	if l.err == nil && l.sink != nil {
		l.sink(ev)
	}
}

func isSpace(c byte) bool {
	return c == ' ' || c == '\t'
}

func isWordStart(c byte) bool {
	return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
}

func isWordChar(c byte) bool {
	return isWordStart(c) || (c >= '0' && c <= '9') || c == '-'
}

func isHex(c byte) bool {
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')
}

func hexVal(c byte) int {
	switch {
	case c >= '0' && c <= '9':
		return int(c - '0')
	case c >= 'a' && c <= 'f':
		return int(c-'a') + 10
	default:
		return int(c-'A') + 10
	}
}

// compile-time guard on total resident state size (64 KiB ceiling).
var _ [64 * 1024]byte = [64 * 1024]byte{}

func init() {
	var x Lexer
	if sizeOfLexer := int(unsafeSizeof(x)); sizeOfLexer > 64*1024 {
		panic("streamlex: Lexer exceeds 64 KiB resident state")
	}
}
