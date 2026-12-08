package indentlex

const (
	maxIndentDepth  = 1024
	maxBracketDepth = 1024
)

const (
	// MaxIndentDepth is the largest number of simultaneously open
	// indentation levels.
	MaxIndentDepth = maxIndentDepth
	// MaxBracketDepth is the largest number of simultaneously open
	// parentheses, square brackets and braces.
	MaxBracketDepth = maxBracketDepth
)

type state uint8

const (
	stateBOL state = iota
	stateCode
	stateIdentifier
	stateNumber
	stateSlash
	stateComment
	stateStringQuote
	stateString
	stateStringEscape
	stateTriple
	stateCR
	stateSlashCR
)

// Sink receives lexical events in input order. Returning an error stops
// lexing and makes the error sticky on the lexer.
type Sink func(Token) error

// Handler is an alias for Sink.
type Handler = Sink

// Lexer is a re-entrant, single-owner streaming lexer. A Lexer must not be
// used concurrently by multiple goroutines; independent Lexer values can be
// used in parallel.
//
// Lexer has a fixed working set. It never buffers source text, tokens or
// indentation prefixes. At most maxIndentDepth indentation levels and
// maxBracketDepth open brackets can be active at once.
type Lexer struct {
	sink Sink

	input    []byte
	inputPos int

	finishPending bool
	finished      bool
	endDedents    bool
	err           error

	hasToken bool
	token    Token

	dedentRemaining int
	dedentOffset    int
	dedentLine      int
	dedentColumn    int

	mode state

	offset int
	line   int
	column int

	lineStartOffset int
	lineStartLine   int

	lineHasCode    bool
	suppressIndent bool

	indentColumn int
	indentSpaces bool
	indentTabs   bool
	indentStack  [maxIndentDepth]int32
	indentDepth  int
	bracketStack [maxBracketDepth]byte
	bracketDepth int

	tokenStartOffset int
	tokenStartLine   int
	tokenStartColumn int

	identifierLength int
	identifierBytes  [2]byte
	numberPrevious   byte

	stringQuote    byte
	stringQuoteRun int
	stringEscapeTo state

	skipLF bool

	newlineStartOffset  int
	newlineStartLine    int
	newlineStartColumn  int
	newlineContinuation bool
}

// NewLexer constructs a lexer.
//
// Without an argument, the lexer has no sink and events are consumed with
// Next. If a sink is supplied, Feed dispatches events directly to it and Next
// is not used. Extra sink arguments are ignored.
func NewLexer(sinks ...Sink) *Lexer {
	l := &Lexer{
		mode:          stateBOL,
		line:          1,
		column:        1,
		lineStartLine: 1,
	}
	if len(sinks) != 0 {
		l.sink = sinks[0]
	}
	return l
}

// New is an alias for NewLexer.
func New(sinks ...Sink) *Lexer { return NewLexer(sinks...) }

// Reset reinitializes a lexer so it can lex another stream without allocating
// a new Lexer. With no argument the current sink (or pull mode) is retained.
// The reset itself performs no heap allocation.
func (l *Lexer) Reset(sinks ...Sink) {
	if l == nil {
		return
	}
	if len(sinks) != 0 {
		l.sink = sinks[0]
	}
	l.input = nil
	l.inputPos = 0
	l.finishPending = false
	l.finished = false
	l.endDedents = false
	l.err = nil
	l.hasToken = false
	l.token = Token{}
	l.dedentRemaining = 0
	l.dedentOffset = 0
	l.dedentLine = 0
	l.dedentColumn = 0
	l.mode = stateBOL
	l.offset = 0
	l.line = 1
	l.column = 1
	l.lineStartOffset = 0
	l.lineStartLine = 1
	l.lineHasCode = false
	l.suppressIndent = false
	l.indentColumn = 0
	l.indentSpaces = false
	l.indentTabs = false
	l.indentDepth = 0
	l.bracketDepth = 0
	l.tokenStartOffset = 0
	l.tokenStartLine = 0
	l.tokenStartColumn = 0
	l.identifierLength = 0
	l.identifierBytes = [2]byte{}
	l.numberPrevious = 0
	l.stringQuote = 0
	l.stringQuoteRun = 0
	l.stringEscapeTo = stateBOL
	l.skipLF = false
	l.newlineStartOffset = 0
	l.newlineStartLine = 0
	l.newlineStartColumn = 0
	l.newlineContinuation = false
}

// SetSink installs or removes a sink. It must be called before any input has
// been fed. Passing nil selects pull mode.
func (l *Lexer) SetSink(sink Sink) error {
	if l == nil {
		return ErrNilLexer
	}
	if l.offset != 0 || l.inputPos != 0 || l.finishPending || l.finished {
		return l.fail(ErrorFinished, "cannot change sink after lexing has started")
	}
	l.sink = sink
	return nil
}

// ErrNilLexer is returned by operations invoked on a nil *Lexer.
var ErrNilLexer error = &LexError{Msg: "nil lexer"}

// Feed supplies the next source fragment.
//
// In sink mode Feed processes the complete fragment before returning. In pull
// mode Feed makes the fragment available to Next; the caller must drain Next
// before supplying another non-empty fragment. No source bytes are copied or
// retained after the fragment has been consumed.
func (l *Lexer) Feed(data []byte) error {
	if l == nil {
		return ErrNilLexer
	}
	l.ensureInitialized()
	if l.err != nil {
		return l.err
	}
	if l.finishPending || l.finished {
		return l.fail(ErrorFinished, "feed after finish")
	}

	if l.sink == nil {
		if l.inputPos < len(l.input) {
			return l.fail(ErrorBackpressure, "previous input fragment has not been drained")
		}
		l.input = data
		l.inputPos = 0
		return nil
	}

	l.input = data
	l.inputPos = 0
	l.drive()
	l.input = nil
	l.inputPos = 0
	return l.err
}

// Next returns the next event in pull mode. It returns false when the current
// fragment is exhausted, when end of input has not yet been requested with
// Finish, or after Finish has produced every remaining event.
func (l *Lexer) Next() (Token, bool) {
	if l == nil {
		return Token{}, false
	}
	l.ensureInitialized()
	return l.pump()
}

// Scan is an alias for Next.
func (l *Lexer) Scan() (Token, bool) { return l.Next() }

// Finish marks end of input. In sink mode it dispatches synthetic end-of-line
// and dedent events before returning. In pull mode it arranges for those
// events to be returned by subsequent Next calls; errors are reported by
// Next/Err.
func (l *Lexer) Finish() error {
	if l == nil {
		return ErrNilLexer
	}
	l.ensureInitialized()
	if l.err != nil {
		return l.err
	}
	if l.finishPending || l.finished {
		return nil
	}
	l.finishPending = true
	if l.sink != nil {
		l.drive()
	}
	return l.err
}

// Close is an alias for Finish.
func (l *Lexer) Close() error { return l.Finish() }

// Lex streams src to sink and finishes the stream.
func Lex(src []byte, sink Sink) error {
	if sink == nil {
		l := NewLexer()
		if err := l.Feed(src); err != nil {
			return err
		}
		if err := l.Finish(); err != nil {
			return err
		}
		for {
			if _, ok := l.Next(); !ok {
				break
			}
		}
		return l.Err()
	}
	l := NewLexer(sink)
	if err := l.Feed(src); err != nil {
		return err
	}
	return l.Finish()
}

func (l *Lexer) ensureInitialized() {
	if l.line == 0 {
		l.line = 1
		l.column = 1
		l.lineStartLine = 1
		l.mode = stateBOL
	}
}

// Tokens lexes src into a slice. It is a convenience API; streaming callers
// that care about allocations should use a Sink or Next.
func Tokens(src []byte) ([]Token, error) {
	l := NewLexer()
	if err := l.Feed(src); err != nil {
		return nil, err
	}
	if err := l.Finish(); err != nil {
		return nil, err
	}
	var out []Token
	for {
		tok, ok := l.Next()
		if !ok {
			break
		}
		out = append(out, tok)
	}
	return out, l.Err()
}

func (l *Lexer) drive() {
	for {
		_, ok := l.pump()
		if !ok {
			return
		}
	}
}

func (l *Lexer) pump() (Token, bool) {
	for {
		if l.err != nil {
			return Token{}, false
		}
		if l.hasToken {
			tok := l.token
			l.hasToken = false
			return tok, true
		}
		if l.dedentRemaining > 0 {
			l.emitDedent()
			continue
		}
		if l.inputPos < len(l.input) {
			l.step()
			continue
		}
		if l.finishPending {
			if l.finished {
				return Token{}, false
			}
			l.stepFinal()
			continue
		}
		return Token{}, false
	}
}

func (l *Lexer) deliver(tok Token) {
	if l.sink != nil {
		if l.err == nil {
			l.err = l.sink(tok)
		}
		return
	}
	if !l.hasToken {
		l.token = tok
		l.hasToken = true
	}
}

func (l *Lexer) emitDedent() {
	tok := Token{
		Kind:      Dedent,
		Start:     l.dedentOffset,
		End:       l.dedentOffset,
		Line:      l.dedentLine,
		Column:    l.dedentColumn,
		EndLine:   l.dedentLine,
		EndColumn: l.dedentColumn,
	}
	l.dedentRemaining--
	l.deliver(tok)
}

func (l *Lexer) currentByte() byte { return l.input[l.inputPos] }

func (l *Lexer) take() {
	l.inputPos++
	l.offset++
	l.column++
}

func (l *Lexer) takeCR() {
	l.inputPos++
	l.offset++
}

func (l *Lexer) takeLF() {
	l.inputPos++
	l.offset++
	l.line++
	l.column = 1
}

func (l *Lexer) takeSkippedLF() {
	l.inputPos++
	l.offset++
}

func (l *Lexer) tokenSpan(kind Kind, startOffset, startLine, startColumn int) Token {
	return Token{
		Kind:      kind,
		Start:     startOffset,
		End:       l.offset,
		Line:      startLine,
		Column:    startColumn,
		EndLine:   l.line,
		EndColumn: l.column,
	}
}

func (l *Lexer) step() {
	if l.skipLF {
		if l.currentByte() == '\n' {
			l.takeSkippedLF()
			l.skipLF = false
			return
		}
		l.skipLF = false
	}

	switch l.mode {
	case stateBOL:
		l.stepBOL()
	case stateCode:
		l.stepCode()
	case stateIdentifier:
		l.stepIdentifier()
	case stateNumber:
		l.stepNumber()
	case stateSlash:
		l.stepSlash()
	case stateComment:
		l.stepComment()
	case stateStringQuote:
		l.stepStringQuote()
	case stateString:
		l.stepString()
	case stateStringEscape:
		l.stepStringEscape()
	case stateTriple:
		l.stepTriple()
	case stateCR:
		l.stepCR()
	case stateSlashCR:
		l.stepCR()
	}
}

func (l *Lexer) stepBOL() {
	b := l.currentByte()

	if b == ' ' || b == '\t' || b == '\f' {
		if l.bracketDepth == 0 && !l.suppressIndent {
			if !l.collectIndent(b) {
				return
			}
		}
		l.take()
		return
	}

	if b == '#' {
		l.take()
		l.mode = stateComment
		return
	}

	if b == '\n' {
		l.beginNewline(false)
		l.takeLF()
		l.mode = stateBOL
		l.completeNewline()
		return
	}
	if b == '\r' {
		l.beginNewline(false)
		l.takeCR()
		l.mode = stateCR
		return
	}

	l.mode = stateCode
	if l.bracketDepth == 0 && !l.suppressIndent {
		if !l.applyIndent() {
			return
		}
	}
	l.lineHasCode = true
}

func (l *Lexer) collectIndent(b byte) bool {
	switch b {
	case ' ':
		if l.indentTabs {
			l.fail(ErrorMixedIndent, "mixed tabs and spaces in indentation")
			return false
		}
		l.indentSpaces = true
		l.indentColumn++
		return true
	case '\t':
		if l.indentSpaces {
			l.fail(ErrorMixedIndent, "mixed tabs and spaces in indentation")
			return false
		}
		l.indentTabs = true
		l.indentColumn += 8 - l.indentColumn%8
		return true
	case '\f':
		l.indentColumn = 0
		return true
	default:
		return true
	}
}

func (l *Lexer) applyIndent() bool {
	column := l.indentColumn
	top := 0
	if l.indentDepth > 0 {
		top = int(l.indentStack[l.indentDepth-1])
	}

	if column > top {
		if l.indentDepth == maxIndentDepth {
			l.fail(ErrorIndentTooDeep, "indentation nesting limit exceeded")
			return false
		}
		l.indentStack[l.indentDepth] = int32(column)
		l.indentDepth++
		tok := Token{
			Kind:      Indent,
			Start:     l.lineStartOffset,
			End:       l.offset,
			Line:      l.lineStartLine,
			Column:    1,
			EndLine:   l.line,
			EndColumn: l.column,
		}
		l.deliver(tok)
		return true
	}

	if column == top {
		return true
	}

	target := -1
	for i := l.indentDepth - 1; i >= 0; i-- {
		if int(l.indentStack[i]) == column {
			target = i
			break
		}
	}
	if target < 0 && column != 0 {
		l.fail(ErrorInconsistentIndent, "unindent does not match any outer indentation level")
		return false
	}

	count := l.indentDepth - target - 1
	l.indentDepth = target + 1
	if count == 0 {
		return true
	}
	l.dedentRemaining = count
	l.dedentOffset = l.lineStartOffset
	l.dedentLine = l.lineStartLine
	l.dedentColumn = 1
	return true
}

func (l *Lexer) stepCode() {
	b := l.currentByte()

	switch b {
	case ' ', '\t', '\f':
		l.take()
		return
	case '\n':
		l.beginNewline(false)
		l.takeLF()
		l.mode = stateBOL
		l.completeNewline()
		return
	case '\r':
		l.beginNewline(false)
		l.takeCR()
		l.mode = stateCR
		return
	case '#':
		l.take()
		l.mode = stateComment
		return
	case '\\':
		l.tokenStartOffset = l.offset
		l.tokenStartLine = l.line
		l.tokenStartColumn = l.column
		l.take()
		l.mode = stateSlash
		return
	case '"', '\'':
		l.beginQuotedString(b, false)
		return
	}

	if isIdentifierStart(b) {
		l.tokenStartOffset = l.offset
		l.tokenStartLine = l.line
		l.tokenStartColumn = l.column
		l.identifierLength = 1
		l.identifierBytes[0] = b
		l.identifierBytes[1] = 0
		l.take()
		l.mode = stateIdentifier
		return
	}
	if b >= '0' && b <= '9' {
		l.tokenStartOffset = l.offset
		l.tokenStartLine = l.line
		l.tokenStartColumn = l.column
		l.numberPrevious = b
		l.take()
		l.mode = stateNumber
		return
	}

	if !l.updateBracket(b) {
		return
	}
	startOffset := l.offset
	startLine := l.line
	startColumn := l.column
	l.take()
	l.deliver(Token{
		Kind:      Operator,
		Start:     startOffset,
		End:       l.offset,
		Line:      startLine,
		Column:    startColumn,
		EndLine:   l.line,
		EndColumn: l.column,
	})
}

func (l *Lexer) stepIdentifier() {
	b := l.currentByte()

	if isIdentifierContinue(b) {
		if l.identifierLength < len(l.identifierBytes) {
			l.identifierBytes[l.identifierLength] = b
		}
		l.identifierLength++
		l.take()
		return
	}

	if b == '"' || b == '\'' {
		if l.validStringPrefix() {
			l.beginQuotedString(b, true)
			return
		}
	}

	l.mode = stateCode
	l.deliver(l.tokenSpan(
		Identifier,
		l.tokenStartOffset,
		l.tokenStartLine,
		l.tokenStartColumn,
	))
}

func (l *Lexer) stepNumber() {
	b := l.currentByte()
	if isNumberContinue(b, l.numberPrevious) {
		l.numberPrevious = b
		l.take()
		return
	}

	l.mode = stateCode
	l.deliver(l.tokenSpan(
		Literal,
		l.tokenStartOffset,
		l.tokenStartLine,
		l.tokenStartColumn,
	))
}

func (l *Lexer) stepSlash() {
	b := l.currentByte()
	switch b {
	case '\n':
		l.beginNewline(true)
		l.takeLF()
		l.mode = stateBOL
		l.completeNewline()
		return
	case '\r':
		l.beginNewline(true)
		l.takeCR()
		l.mode = stateSlashCR
		return
	}

	l.mode = stateCode
	l.deliver(l.tokenSpan(
		Operator,
		l.tokenStartOffset,
		l.tokenStartLine,
		l.tokenStartColumn,
	))
}

func (l *Lexer) stepComment() {
	b := l.currentByte()
	switch b {
	case '\n':
		l.beginNewline(false)
		l.takeLF()
		l.mode = stateBOL
		l.completeNewline()
	case '\r':
		l.beginNewline(false)
		l.takeCR()
		l.mode = stateCR
	default:
		l.take()
	}
}

func (l *Lexer) beginQuotedString(quote byte, prefixed bool) {
	if !prefixed {
		l.tokenStartOffset = l.offset
		l.tokenStartLine = l.line
		l.tokenStartColumn = l.column
	}
	l.stringQuote = quote
	l.stringQuoteRun = 1
	l.take()
	l.mode = stateStringQuote
}

func (l *Lexer) validStringPrefix() bool {
	if l.identifierLength < 1 || l.identifierLength > 2 {
		return false
	}
	a := lowerASCII(l.identifierBytes[0])
	if l.identifierLength == 1 {
		return a == 'r' || a == 'u' || a == 'b' || a == 'f'
	}
	b := lowerASCII(l.identifierBytes[1])
	return (a == 'b' && b == 'r') ||
		(a == 'r' && b == 'b') ||
		(a == 'f' && b == 'r') ||
		(a == 'r' && b == 'f')
}

func (l *Lexer) stepStringQuote() {
	b := l.currentByte()
	if b == l.stringQuote {
		l.take()
		l.stringQuoteRun++
		if l.stringQuoteRun == 3 {
			l.stringQuoteRun = 0
			l.mode = stateTriple
		}
		return
	}

	if l.stringQuoteRun == 2 {
		l.mode = stateCode
		l.deliver(l.tokenSpan(
			Literal,
			l.tokenStartOffset,
			l.tokenStartLine,
			l.tokenStartColumn,
		))
		return
	}

	l.mode = stateString
}

func (l *Lexer) stepString() {
	b := l.currentByte()
	switch b {
	case '\\':
		l.take()
		l.stringEscapeTo = stateString
		l.mode = stateStringEscape
	case l.stringQuote:
		l.take()
		l.mode = stateCode
		l.deliver(l.tokenSpan(
			Literal,
			l.tokenStartOffset,
			l.tokenStartLine,
			l.tokenStartColumn,
		))
	case '\n', '\r':
		l.fail(ErrorUnterminatedString, "unterminated string literal")
	default:
		l.take()
	}
}

func (l *Lexer) stepStringEscape() {
	to := l.stringEscapeTo
	b := l.currentByte()
	switch b {
	case '\n':
		l.takeLF()
	case '\r':
		l.takeCR()
		l.line++
		l.column = 1
		l.skipLF = true
	default:
		l.take()
	}
	if to == stateTriple {
		l.stringQuoteRun = 0
	}
	l.mode = to
}

func (l *Lexer) stepTriple() {
	b := l.currentByte()
	if b == l.stringQuote {
		l.take()
		l.stringQuoteRun++
		if l.stringQuoteRun == 3 {
			l.stringQuoteRun = 0
			l.mode = stateCode
			l.deliver(l.tokenSpan(
				Literal,
				l.tokenStartOffset,
				l.tokenStartLine,
				l.tokenStartColumn,
			))
		}
		return
	}

	l.stringQuoteRun = 0
	switch b {
	case '\\':
		l.take()
		l.stringEscapeTo = stateTriple
		l.mode = stateStringEscape
	case '\n':
		l.takeLF()
	case '\r':
		l.takeCR()
		l.line++
		l.column = 1
		l.skipLF = true
	default:
		l.take()
	}
}

func (l *Lexer) stepCR() {
	b := l.currentByte()
	if b == '\n' {
		l.takeLF()
		l.mode = stateBOL
		l.completeNewline()
		return
	}

	l.line++
	l.column = 1
	l.mode = stateBOL
	l.completeNewline()
}

func (l *Lexer) beginNewline(continuation bool) {
	l.newlineStartOffset = l.offset
	l.newlineStartLine = l.line
	l.newlineStartColumn = l.column
	l.newlineContinuation = continuation
}

func (l *Lexer) completeNewline() {
	emit := l.bracketDepth == 0 && l.lineHasCode && !l.newlineContinuation
	if emit {
		l.deliver(Token{
			Kind:      Newline,
			Start:     l.newlineStartOffset,
			End:       l.offset,
			Line:      l.newlineStartLine,
			Column:    l.newlineStartColumn,
			EndLine:   l.line,
			EndColumn: l.column,
		})
	}
	if l.bracketDepth == 0 && !l.newlineContinuation {
		l.lineHasCode = false
	}
	l.suppressIndent = l.newlineContinuation
	l.indentColumn = 0
	l.indentSpaces = false
	l.indentTabs = false
	l.lineStartOffset = l.offset
	l.lineStartLine = l.line
}

func (l *Lexer) updateBracket(b byte) bool {
	switch b {
	case '(', '[', '{':
		if l.bracketDepth == maxBracketDepth {
			l.fail(ErrorBracketMismatch, "bracket nesting limit exceeded")
			return false
		}
		close := byte(')')
		switch b {
		case '[':
			close = ']'
		case '{':
			close = '}'
		}
		l.bracketStack[l.bracketDepth] = close
		l.bracketDepth++
	case ')', ']', '}':
		if l.bracketDepth == 0 {
			l.fail(ErrorBracketMismatch, "unmatched closing bracket")
			return false
		}
		if l.bracketStack[l.bracketDepth-1] != b {
			l.fail(ErrorBracketMismatch, "mismatched closing bracket")
			return false
		}
		l.bracketDepth--
	}
	return true
}

func (l *Lexer) stepFinal() {
	switch l.mode {
	case stateIdentifier:
		l.mode = stateCode
		l.deliver(l.tokenSpan(
			Identifier,
			l.tokenStartOffset,
			l.tokenStartLine,
			l.tokenStartColumn,
		))
		return
	case stateNumber:
		l.mode = stateCode
		l.deliver(l.tokenSpan(
			Literal,
			l.tokenStartOffset,
			l.tokenStartLine,
			l.tokenStartColumn,
		))
		return
	case stateSlash:
		l.mode = stateCode
		l.deliver(l.tokenSpan(
			Operator,
			l.tokenStartOffset,
			l.tokenStartLine,
			l.tokenStartColumn,
		))
		return
	case stateStringQuote:
		if l.stringQuoteRun == 2 {
			l.mode = stateCode
			l.deliver(l.tokenSpan(
				Literal,
				l.tokenStartOffset,
				l.tokenStartLine,
				l.tokenStartColumn,
			))
			return
		}
		l.fail(ErrorUnterminatedString, "unterminated string literal")
		return
	case stateString, stateStringEscape, stateTriple:
		l.fail(ErrorUnterminatedString, "unterminated string literal")
		return
	case stateComment:
		l.mode = stateCode
		return
	case stateCR:
		l.line++
		l.column = 1
		l.mode = stateBOL
		l.completeNewline()
		return
	case stateSlashCR:
		l.line++
		l.column = 1
		l.mode = stateBOL
		l.completeNewline()
		return
	}

	if l.bracketDepth != 0 {
		l.fail(ErrorBrokenBracket, "unclosed bracket at end of input")
		return
	}
	if l.lineHasCode {
		l.lineHasCode = false
		l.deliver(Token{
			Kind:      Newline,
			Start:     l.offset,
			End:       l.offset,
			Line:      l.line,
			Column:    l.column,
			EndLine:   l.line,
			EndColumn: l.column,
		})
		return
	}
	if !l.endDedents {
		l.endDedents = true
		l.dedentRemaining = l.indentDepth
		l.indentDepth = 0
		l.dedentOffset = l.offset
		l.dedentLine = l.line
		l.dedentColumn = l.column
	}
	if l.dedentRemaining == 0 {
		l.finished = true
	}
}

func (l *Lexer) fail(code ErrorCode, message string) error {
	if l.err == nil {
		l.err = &LexError{
			Code:   code,
			Offset: l.offset,
			Line:   l.line,
			Column: l.column,
			Msg:    message,
		}
	}
	return l.err
}

func isIdentifierStart(b byte) bool {
	return b == '_' ||
		(b >= 'a' && b <= 'z') ||
		(b >= 'A' && b <= 'Z') ||
		b >= 0x80
}

func isIdentifierContinue(b byte) bool {
	return isIdentifierStart(b) || (b >= '0' && b <= '9')
}

func isNumberContinue(b, previous byte) bool {
	if (b >= '0' && b <= '9') ||
		(b >= 'a' && b <= 'z') ||
		(b >= 'A' && b <= 'Z') ||
		b == '_' || b == '.' {
		return true
	}
	if b == '+' || b == '-' {
		return previous == 'e' || previous == 'E' ||
			previous == 'p' || previous == 'P'
	}
	return false
}

func lowerASCII(b byte) byte {
	if b >= 'A' && b <= 'Z' {
		return b + ('a' - 'A')
	}
	return b
}
