package sparql

import (
	"unicode"
	"unicode/utf8"
)

// TokenKind is the broad lexical class produced by Scanner.
type TokenKind uint8

const (
	TokenInvalid TokenKind = iota
	TokenComment
	TokenKeyword
	TokenWord
	TokenIRI
	TokenPrefixedName
	TokenBlankNode
	TokenString
	TokenLangTag
	TokenNumber
	TokenVariable
	TokenPunctuation
)

// Token is one complete lexical token. Its Span always refers to original
// bytes. Text is the decoded spelling used for keyword/operator matching;
// Value carries decoded content where relevant.
type Token struct {
	Kind     TokenKind
	Span     Span
	Text     string
	Value    string
	Keyword  string
	Prefix   string
	Local    string
	Language string
}

type lexMode uint8

const (
	modeNormal lexMode = iota
	modeWord
	modeNumber
	modeComment
	modeIRI
	modeShortString
	modeLongString
	modeQuoteCandidate
	modePunctCandidate
	modeVariableCandidate
	modeLang
)

type numberPhase uint8

const (
	numInteger numberPhase = iota
	numDot
	numFraction
	numExponentMarker
	numExponentSign
	numExponentDigits
)

type langPhase uint8

const (
	langFirst langPhase = iota
	langLetters
	langAfterDash
	langSegment
)

type atomStatus uint8

const (
	atomNone atomStatus = iota
	atomRune
	atomWait
)

type atom struct {
	r       rune
	start   Position
	end     Position
	escaped bool
}

// Scanner is an incremental SPARQL 1.1 lexer. It retains only the current
// token bytes and a tiny suffix needed to complete a split escape/delimiter.
type Scanner struct {
	onToken func(Token) error

	data      []byte
	i         int
	dataBase  int64
	fedOffset int64
	hold      []byte
	holdBase  int64
	eof       bool
	line      int
	lineStart int64

	mode  lexMode
	text  []byte
	start Position
	kind  TokenKind

	quote      rune
	quoteCount int
	quoteEnd   Position
	iriFirst   bool

	escapeNext  bool
	escapeStart Position

	wordEscape bool

	numberPhase numberPhase
	langPhase   langPhase

	candRune    rune
	candStart   Position
	candEnd     Position
	candEscaped bool

	failed error
}

// NewScanner creates a lexer that delivers complete tokens to onToken.
func NewScanner(onToken func(Token) error) *Scanner {
	return &Scanner{onToken: onToken, line: 1}
}

// Feed consumes one arbitrary byte chunk. Chunk boundaries do not affect
// token boundaries or coordinates.
func (s *Scanner) Feed(chunk []byte) error {
	if s.failed != nil {
		return s.failed
	}
	if len(s.hold) > 0 {
		s.data = append(s.hold, chunk...)
		s.dataBase = s.holdBase
		s.hold = nil
	} else {
		s.data = chunk
		s.dataBase = s.fedOffset
	}
	s.i = 0
	s.fedOffset += int64(len(chunk))
	s.eof = false
	return s.scan()
}

// Finish marks end of input and flushes or rejects the final lexical construct.
func (s *Scanner) Finish() error {
	if s.failed != nil {
		return s.failed
	}
	if len(s.hold) > 0 {
		s.data = append(s.hold, nil...)
		s.dataBase = s.holdBase
		s.hold = nil
		s.i = 0
		s.eof = true
		return s.scan()
	}
	s.eof = true
	return s.finishEOF()
}

// CurrentPosition returns the position at the scanner's current byte index.
func (s *Scanner) CurrentPosition() Position {
	return s.positionAt(s.dataBase + int64(s.i))
}

func (s *Scanner) positionAt(offset int64) Position {
	column := int(offset-s.lineStart) + 1
	if column < 1 {
		column = 1
	}
	return Position{Offset: offset, Line: s.line, Column: column}
}

func (s *Scanner) scan() error {
	for s.i < len(s.data) {
		start := s.positionAt(s.dataBase + int64(s.i))
		if err := s.step(start); err != nil {
			s.failed = err
			return err
		}
	}
	if s.eof {
		if err := s.finishEOF(); err != nil {
			s.failed = err
			return err
		}
	}
	return nil
}

func (s *Scanner) consumeByte() byte {
	b := s.data[s.i]
	s.i++
	if b == '\n' {
		s.line++
		s.lineStart = s.dataBase + int64(s.i)
	}
	return b
}

func (s *Scanner) advanceBytes(n int) {
	for k := 0; k < n && s.i < len(s.data); k++ {
		b := s.data[s.i]
		s.i++
		if b == '\n' {
			s.line++
			s.lineStart = s.dataBase + int64(s.i)
		}
	}
}

func (s *Scanner) suspendAtCurrent() {
	s.hold = append(s.hold[:0], s.data[s.i:]...)
	s.holdBase = s.dataBase + int64(s.i)
	s.i = len(s.data)
}

func (s *Scanner) writeRune(r rune) {
	var encoded [4]byte
	n := utf8.EncodeRune(encoded[:], r)
	s.text = append(s.text, encoded[:n]...)
}

func (s *Scanner) writeByte(b byte) {
	s.text = append(s.text, b)
}

func (s *Scanner) emit(token Token) error {
	if s.onToken == nil {
		return nil
	}
	return s.onToken(token)
}

func (s *Scanner) readUChar(start Position) (rune, *ParseError, atomStatus) {
	if s.i+1 >= len(s.data) {
		if !s.eof {
			s.suspendAtCurrent()
			return 0, nil, atomWait
		}
		return 0, nil, atomNone
	}
	if s.data[s.i+1] != 'u' && s.data[s.i+1] != 'U' {
		return 0, nil, atomNone
	}
	escapeKind := s.data[s.i+1]
	hexWidth := 4
	if escapeKind == 'U' {
		hexWidth = 8
	}
	needed := 2 + hexWidth
	available := len(s.data) - s.i
	checked := available
	if checked > needed {
		checked = needed
	}
	for i := 2; i < checked; i++ {
		c := s.data[s.i+i]
		if !isHexDigit(c) {
			at := positionAt(start, i)
			return 0, parseError(ErrInvalidEscape, at, at,
				"invalid hexadecimal byte %q in \\%c escape", c, escapeKind), atomNone
		}
	}
	if available < needed {
		if s.eof {
			end := positionAt(start, available)
			return 0, parseError(ErrInvalidEscape, start, end,
				"incomplete \\%c escape: expected %d hexadecimal digits", escapeKind, hexWidth), atomNone
		}
		s.suspendAtCurrent()
		return 0, nil, atomWait
	}

	var codePoint rune
	for i := 2; i < needed; i++ {
		codePoint = codePoint<<4 | rune(hexValue(s.data[s.i+i]))
	}
	if codePoint > unicode.MaxRune || (codePoint >= 0xD800 && codePoint <= 0xDFFF) {
		end := positionAt(start, needed)
		return 0, parseError(ErrInvalidEscape, start, end,
			"invalid Unicode code point U+%0*X in \\%c escape", hexWidth, codePoint, escapeKind), atomNone
	}
	s.advanceBytes(needed)
	return codePoint, nil, atomRune
}

func (s *Scanner) readUTF8() (rune, *ParseError, bool) {
	b := s.data[s.i]
	r, size := utf8.DecodeRune(s.data[s.i:])
	if r == utf8.RuneError && size == 1 {
		expected := utf8.RuneLen(r)
		if expected < 0 {
			expected = 1
		}
		available := len(s.data) - s.i
		if !s.eof && available < expected && isUTF8Lead(b) {
			s.suspendAtCurrent()
			return 0, nil, false
		}
		at := s.positionAt(s.dataBase + int64(s.i))
		return 0, parseError(ErrInvalidUTF8, at, at, "invalid UTF-8 byte 0x%02X", b), false
	}
	s.advanceBytes(size)
	return r, nil, true
}

func (s *Scanner) readAtom(start Position) (atom, error, bool) {
	b := s.data[s.i]
	if b == '\\' {
		r, perr, status := s.readUChar(start)
		if perr != nil {
			return atom{}, perr, false
		}
		if status == atomWait {
			return atom{}, nil, false
		}
		if status == atomRune {
			return atom{r: r, start: start, end: s.CurrentPosition(), escaped: true}, nil, true
		}
	}
	if b >= 0x80 {
		r, perr, ok := s.readUTF8()
		if perr != nil {
			return atom{}, perr, false
		}
		if !ok {
			return atom{}, nil, false
		}
		return atom{r: r, start: start, end: s.CurrentPosition()}, nil, true
	}
	s.consumeByte()
	return atom{r: rune(b), start: start, end: s.CurrentPosition()}, nil, true
}

func (s *Scanner) step(start Position) error {
	switch s.mode {
	case modeNormal:
		return s.stepNormal(start)
	case modeWord:
		return s.stepWord(start)
	case modeNumber:
		return s.stepNumber(start)
	case modeComment:
		return s.stepComment(start)
	case modeIRI:
		return s.stepIRI(start)
	case modeShortString, modeLongString:
		return s.stepString(start)
	case modeQuoteCandidate:
		return s.stepQuoteCandidate(start)
	case modePunctCandidate:
		return s.stepPunctCandidate(start)
	case modeVariableCandidate:
		return s.stepVariableCandidate(start)
	case modeLang:
		return s.stepLang(start)
	default:
		return parseError(ErrSyntax, start, start, "internal lexer state %d", s.mode)
	}
}

func (s *Scanner) stepNormal(start Position) error {
	for s.i < len(s.data) {
		b := s.data[s.i]
		if b == ' ' || b == '\t' || b == '\r' {
			s.i++
			continue
		}
		if b == '\n' {
			s.consumeByte()
			continue
		}
		break
	}
	if s.i >= len(s.data) {
		return nil
	}
	a, perr, ok := s.readAtom(s.CurrentPosition())
	if perr != nil || !ok {
		return perr
	}
	return s.handleNormalAtom(a)
}

func (s *Scanner) handleNormalAtom(a atom) error {
	r := a.r
	if isWhitespaceRune(r) {
		return nil
	}
	switch r {
	case '#':
		s.mode = modeComment
		s.start = a.start
		s.text = s.text[:0]
		return nil
	case '\'', '"':
		s.mode = modeQuoteCandidate
		s.quote = r
		s.quoteCount = 1
		s.start = a.start
		s.quoteEnd = a.end
		s.text = s.text[:0]
		return nil
	case '<':
		s.mode = modeIRI
		s.iriFirst = true
		s.start = a.start
		s.text = s.text[:0]
		return nil
	case '?', '$':
		s.mode = modeVariableCandidate
		s.candRune = r
		s.candStart = a.start
		s.candEnd = a.end
		s.candEscaped = a.escaped
		return nil
	case '@':
		s.mode = modeLang
		s.langPhase = langFirst
		s.start = a.start
		s.text = s.text[:0]
		return nil
	}

	if r >= '0' && r <= '9' {
		s.mode = modeNumber
		s.numberPhase = numInteger
		s.start = a.start
		s.text = s.text[:0]
		s.writeRune(r)
		return nil
	}
	if r == '_' || r == ':' || unicode.IsLetter(r) {
		s.mode = modeWord
		s.kind = TokenWord
		s.start = a.start
		s.text = s.text[:0]
		s.wordEscape = false
		s.writeRune(r)
		return nil
	}
	if r == '!' || r == '>' || r == '|' || r == '&' || r == '^' {
		s.mode = modePunctCandidate
		s.candRune = r
		s.candStart = a.start
		s.candEnd = a.end
		s.candEscaped = a.escaped
		return nil
	}
	return s.emitPunctAtom(a)
}

func (s *Scanner) stepWord(start Position) error {
	_ = start
	data := s.data
	for s.i < len(data) {
		b := data[s.i]

		if b == '\\' || b >= 0x80 {
			at := s.positionAt(s.dataBase + int64(s.i))
			a, perr, ok := s.readAtom(at)
			if perr != nil {
				return perr
			}
			if !ok {
				return nil
			}
			if err := s.handleWordAtom(a); err != nil {
				return err
			}
			if s.mode != modeWord {
				return nil
			}
			continue
		}

		if s.wordEscape {
			s.wordEscape = false
			if !isPNLocalEscapeByte(b) {
				at := s.positionAt(s.dataBase + int64(s.i))
				return parseError(ErrInvalidEscape, at, at,
					"invalid PN_LOCAL_ESC sequence '\\%c'", rune(b))
			}
			s.text = append(s.text, b)
			s.i++
			continue
		}

		if isWordContinuationByte(b) {
			s.text = append(s.text, b)
			s.i++
			continue
		}

		at := s.positionAt(s.dataBase + int64(s.i))
		if err := s.finishWord(at); err != nil {
			return err
		}
		a, perr, ok := s.readAtom(at)
		if perr != nil {
			return perr
		}
		if !ok {
			return nil
		}
		return s.handleNormalAtom(a)
	}
	return nil
}

func (s *Scanner) handleWordAtom(a atom) error {
	if s.wordEscape {
		s.wordEscape = false
		if a.escaped || a.r > 127 || !isPNLocalEscapeByte(byte(a.r)) {
			return parseError(ErrInvalidEscape, a.start, a.end,
				"invalid PN_LOCAL_ESC sequence '\\%c'", a.r)
		}
		s.writeRune(a.r)
		return nil
	}
	if !a.escaped && a.r == '\\' {
		s.wordEscape = true
		s.escapeStart = a.start
		return nil
	}
	if isWordContinuationRune(a.r) {
		s.writeRune(a.r)
		return nil
	}
	if err := s.finishWord(a.start); err != nil {
		return err
	}
	return s.handleNormalAtom(a)
}

func (s *Scanner) finishWord(end Position) error {
	if s.wordEscape {
		return parseError(ErrInvalidEscape, s.escapeStart, end, "unterminated PN_LOCAL_ESC sequence")
	}
	text := string(s.text)
	token := Token{
		Kind:  s.kind,
		Span:  Span{Start: s.start, End: end},
		Text:  text,
		Value: text,
	}

	if s.kind == TokenVariable {
		token.Kind = TokenVariable
	} else if isKeywordCandidateText(text) {
		if keyword, ok := canonicalKeyword(text); ok {
			token.Kind = TokenKeyword
			token.Keyword = keyword
			token.Text = keyword
			token.Value = text
		} else if prefix, local, blank, ok := splitPrefixedName(text); ok {
			if blank {
				token.Kind = TokenBlankNode
			} else {
				token.Kind = TokenPrefixedName
			}
			token.Prefix = prefix
			token.Local = local
			token.Text = text
			token.Value = text
		} else {
			token.Kind = TokenWord
		}
	} else if prefix, local, blank, ok := splitPrefixedName(text); ok {
		if blank {
			token.Kind = TokenBlankNode
		} else {
			token.Kind = TokenPrefixedName
		}
		token.Prefix = prefix
		token.Local = local
		token.Text = text
		token.Value = text
	} else if isIntegerText(text) {
		token.Kind = TokenNumber
	} else {
		token.Kind = TokenWord
	}

	s.text = s.text[:0]
	s.mode = modeNormal
	s.wordEscape = false
	return s.emit(token)
}

func (s *Scanner) stepNumber(start Position) error {
	a, perr, ok := s.readAtom(start)
	if perr != nil || !ok {
		return perr
	}
	r := a.r
	if r >= '0' && r <= '9' {
		s.writeRune(r)
		switch s.numberPhase {
		case numDot:
			s.numberPhase = numFraction
		case numExponentMarker, numExponentSign:
			s.numberPhase = numExponentDigits
		}
		return nil
	}
	switch r {
	case '.':
		if s.numberPhase == numInteger {
			s.writeByte('.')
			s.numberPhase = numDot
			return nil
		}
	case 'e', 'E':
		if s.numberPhase == numInteger || s.numberPhase == numDot || s.numberPhase == numFraction {
			s.writeRune(r)
			s.numberPhase = numExponentMarker
			return nil
		}
	case '+', '-':
		if s.numberPhase == numExponentMarker {
			s.writeRune(r)
			s.numberPhase = numExponentSign
			return nil
		}
	}
	if err := s.finishNumber(a.start); err != nil {
		return err
	}
	return s.handleNormalAtom(a)
}

func (s *Scanner) finishNumber(end Position) error {
	if s.numberPhase == numExponentMarker || s.numberPhase == numExponentSign {
		return parseError(ErrSyntax, s.start, end, "incomplete numeric exponent")
	}
	text := string(s.text)
	token := Token{Kind: TokenNumber, Span: Span{Start: s.start, End: end}, Text: text, Value: text}
	s.text = s.text[:0]
	s.mode = modeNormal
	return s.emit(token)
}

func (s *Scanner) stepComment(start Position) error {
	_ = start
	for s.i < len(s.data) {
		b := s.data[s.i]
		if b == '\\' || b >= 0x80 {
			at := s.positionAt(s.dataBase + int64(s.i))
			a, perr, ok := s.readAtom(at)
			if perr != nil {
				return perr
			}
			if !ok {
				return nil
			}
			s.writeRune(a.r)
			continue
		}
		if b == '\n' {
			s.consumeByte()
			token := Token{
				Kind:  TokenComment,
				Span:  Span{Start: s.start, End: s.CurrentPosition()},
				Text:  string(s.text),
				Value: string(s.text),
			}
			s.text = s.text[:0]
			s.mode = modeNormal
			return s.emit(token)
		}
		s.text = append(s.text, s.consumeByte())
	}
	return nil
}

func (s *Scanner) stepIRI(start Position) error {
	_ = start
	for s.i < len(s.data) {
		at := s.positionAt(s.dataBase + int64(s.i))
		b := s.data[s.i]
		if b == '\\' || b >= 0x80 {
			a, perr, ok := s.readAtom(at)
			if perr != nil {
				return perr
			}
			if !ok {
				return nil
			}
			if err := s.handleIRIAtom(a); err != nil {
				return err
			}
			if s.mode != modeIRI {
				return nil
			}
			continue
		}
		if b == '>' {
			at := s.positionAt(s.dataBase + int64(s.i))
			a := atom{r: '>', start: at, end: at}
			s.consumeByte()
			a.end = s.CurrentPosition()
			return s.handleIRIAtom(a)
		}
		if s.iriFirst && b == '=' {
			at := s.positionAt(s.dataBase + int64(s.i))
			s.consumeByte()
			return s.handleIRIAtom(atom{r: '=', start: at, end: s.CurrentPosition()})
		}
		if !isIRIContentByte(b) {
			at := s.positionAt(s.dataBase + int64(s.i))
			return parseError(ErrInvalidIRI, at, at, "illegal character %q in IRI reference", rune(b))
		}
		s.text = append(s.text, b)
		s.i++
		s.iriFirst = false
	}
	return nil
}

func (s *Scanner) handleIRIAtom(a atom) error {
	if !a.escaped && a.r == '>' {
		value := string(s.text)
		token := Token{Kind: TokenIRI, Span: Span{Start: s.start, End: a.end}, Text: value, Value: value}
		s.text = s.text[:0]
		s.mode = modeNormal
		return s.emit(token)
	}
	if s.iriFirst && !a.escaped && a.r == '=' {
		s.text = s.text[:0]
		s.mode = modeNormal
		return s.emit(Token{
			Kind: TokenPunctuation, Span: Span{Start: s.start, End: a.end},
			Text: "<=", Value: "<=",
		})
	}
	if !a.escaped && !isIRIContentRune(a.r) {
		return parseError(ErrInvalidIRI, a.start, a.end, "illegal character %q in IRI reference", a.r)
	}
	s.iriFirst = false
	s.writeRune(a.r)
	return nil
}

func (s *Scanner) stepQuoteCandidate(start Position) error {
	a, perr, ok := s.readAtom(start)
	if perr != nil || !ok {
		return perr
	}
	if !a.escaped && a.r == s.quote {
		s.quoteCount++
		s.quoteEnd = a.end
		if s.quoteCount == 3 {
			s.mode = modeLongString
			s.quoteCount = 0
			s.escapeNext = false
			s.text = s.text[:0]
		}
		return nil
	}
	if s.quoteCount == 1 {
		s.mode = modeShortString
		s.escapeNext = false
		s.text = s.text[:0]
		return s.handleStringAtom(a, false)
	}
	token := Token{Kind: TokenString, Span: Span{Start: s.start, End: s.quoteEnd}}
	s.text = s.text[:0]
	s.mode = modeNormal
	if err := s.emit(token); err != nil {
		return err
	}
	return s.handleNormalAtom(a)
}

func (s *Scanner) stepString(start Position) error {
	_ = start
	long := s.mode == modeLongString
	data := s.data
	for s.i < len(data) {
		b := data[s.i]

		if b == '\\' || b >= 0x80 || b == byte(s.quote) {
			at := s.positionAt(s.dataBase + int64(s.i))
			a, perr, ok := s.readAtom(at)
			if perr != nil {
				return perr
			}
			if !ok {
				return nil
			}
			if err := s.handleStringAtom(a, long); err != nil {
				return err
			}
			if s.mode != modeShortString && s.mode != modeLongString {
				return nil
			}
			continue
		}

		if s.escapeNext {
			decoded, ok := decodeStringEscape(rune(b))
			if !ok {
				at := s.positionAt(s.dataBase + int64(s.i))
				return parseError(ErrInvalidEscape, at, at, "invalid string escape '\\%c'", rune(b))
			}
			s.text = append(s.text, string(decoded)...)
			s.escapeNext = false
			s.consumeByte()
			continue
		}

		if long && s.quoteCount > 0 {
			for i := 0; i < s.quoteCount; i++ {
				s.text = append(s.text, byte(s.quote))
			}
			s.quoteCount = 0
		}
		s.text = append(s.text, s.consumeByte())
	}
	return nil
}

func (s *Scanner) handleStringAtom(a atom, long bool) error {
	if s.escapeNext {
		s.escapeNext = false
		if a.escaped {
			s.writeRune(a.r)
			return nil
		}
		decoded, ok := decodeStringEscape(a.r)
		if !ok {
			return parseError(ErrInvalidEscape, a.start, a.end, "invalid string escape '\\%c'", a.r)
		}
		s.writeRune(decoded)
		return nil
	}
	if long && s.quoteCount > 0 && !(a.r == s.quote && !a.escaped) {
		for i := 0; i < s.quoteCount; i++ {
			s.writeRune(s.quote)
		}
		s.quoteCount = 0
	}
	if a.escaped {
		s.writeRune(a.r)
		return nil
	}
	if a.r == '\\' {
		s.escapeNext = true
		s.escapeStart = a.start
		return nil
	}
	if a.r == s.quote {
		if long {
			s.quoteCount++
			if s.quoteCount == 3 {
				return s.emitString(a.end)
			}
			return nil
		}
		return s.emitString(a.end)
	}
	s.writeRune(a.r)
	return nil
}

func (s *Scanner) emitString(end Position) error {
	value := string(s.text)
	token := Token{Kind: TokenString, Span: Span{Start: s.start, End: end}, Text: value, Value: value}
	s.text = s.text[:0]
	s.quoteCount = 0
	s.escapeNext = false
	s.mode = modeNormal
	return s.emit(token)
}

func (s *Scanner) stepPunctCandidate(start Position) error {
	a, perr, ok := s.readAtom(start)
	if perr != nil || !ok {
		return perr
	}
	first := s.candRune
	pair := ""
	if !s.candEscaped && !a.escaped {
		switch first {
		case '!':
			if a.r == '=' {
				pair = "!="
			}
		case '>':
			if a.r == '=' {
				pair = ">="
			}
		case '|':
			if a.r == '|' {
				pair = "||"
			}
		case '&':
			if a.r == '&' {
				pair = "&&"
			}
		case '^':
			if a.r == '^' {
				pair = "^^"
			}
		}
	}
	if pair != "" {
		s.mode = modeNormal
		return s.emit(Token{
			Kind: TokenPunctuation, Span: Span{Start: s.candStart, End: a.end},
			Text: pair, Value: pair,
		})
	}
	s.mode = modeNormal
	if err := s.emitPunctRune(s.candRune, s.candStart, s.candEnd, s.candEscaped); err != nil {
		return err
	}
	return s.handleNormalAtom(a)
}

func (s *Scanner) stepVariableCandidate(start Position) error {
	a, perr, ok := s.readAtom(start)
	if perr != nil || !ok {
		return perr
	}
	if isWordContinuationRune(a.r) {
		s.mode = modeWord
		s.kind = TokenVariable
		s.start = s.candStart
		s.text = s.text[:0]
		s.wordEscape = false
		s.writeRune(a.r)
		return nil
	}
	s.mode = modeNormal
	if err := s.emitPunctRune(s.candRune, s.candStart, s.candEnd, s.candEscaped); err != nil {
		return err
	}
	return s.handleNormalAtom(a)
}

func (s *Scanner) stepLang(start Position) error {
	a, perr, ok := s.readAtom(start)
	if perr != nil || !ok {
		return perr
	}
	r := a.r
	switch s.langPhase {
	case langFirst, langLetters:
		if isASCIILetter(r) {
			s.writeRune(r)
			s.langPhase = langLetters
			return nil
		}
		if r == '-' {
			s.writeByte('-')
			s.langPhase = langAfterDash
			return nil
		}
	case langAfterDash:
		if isASCIIAlphanumeric(r) {
			s.writeRune(r)
			s.langPhase = langSegment
			return nil
		}
	case langSegment:
		if isASCIIAlphanumeric(r) {
			s.writeRune(r)
			return nil
		}
		if r == '-' {
			s.writeByte('-')
			s.langPhase = langAfterDash
			return nil
		}
	}
	if err := s.finishLang(a.start); err != nil {
		return err
	}
	return s.handleNormalAtom(a)
}

func (s *Scanner) finishLang(end Position) error {
	if s.langPhase == langAfterDash || s.langPhase == langFirst {
		return parseError(ErrSyntax, s.start, end, "invalid or incomplete language tag")
	}
	tag := string(s.text)
	token := Token{
		Kind: TokenLangTag, Span: Span{Start: s.start, End: end},
		Text: "@" + tag, Value: tag, Language: tag,
	}
	s.text = s.text[:0]
	s.mode = modeNormal
	return s.emit(token)
}

func (s *Scanner) finishEOF() error {
	switch s.mode {
	case modeNormal:
		return nil
	case modeWord:
		return s.finishWord(s.CurrentPosition())
	case modeNumber:
		return s.finishNumber(s.CurrentPosition())
	case modeComment:
		token := Token{
			Kind: TokenComment, Span: Span{Start: s.start, End: s.CurrentPosition()},
			Text: string(s.text), Value: string(s.text),
		}
		s.text = s.text[:0]
		return s.emit(token)
	case modeIRI:
		return parseError(ErrUnterminatedIRI, s.start, s.CurrentPosition(), "unterminated IRI reference")
	case modeShortString, modeLongString:
		if s.escapeNext {
			return parseError(ErrInvalidEscape, s.escapeStart, s.CurrentPosition(), "incomplete string escape")
		}
		return parseError(ErrUnterminatedLiteral, s.start, s.CurrentPosition(), "unterminated quoted literal")
	case modeQuoteCandidate:
		if s.quoteCount == 2 {
			return s.emit(Token{Kind: TokenString, Span: Span{Start: s.start, End: s.quoteEnd}})
		}
		return parseError(ErrUnterminatedLiteral, s.start, s.CurrentPosition(), "unterminated quoted literal")
	case modePunctCandidate:
		return s.emitPunctRune(s.candRune, s.candStart, s.candEnd, s.candEscaped)
	case modeVariableCandidate:
		return s.emitPunctRune(s.candRune, s.candStart, s.candEnd, s.candEscaped)
	case modeLang:
		return s.finishLang(s.CurrentPosition())
	default:
		return nil
	}
}

func (s *Scanner) emitPunctAtom(a atom) error {
	return s.emitPunctRune(a.r, a.start, a.end, a.escaped)
}

func (s *Scanner) emitPunctRune(r rune, start, end Position, escaped bool) error {
	text := string(r)
	if !escaped && r < 128 {
		text = oneByteStrings[byte(r)]
	}
	return s.emit(Token{
		Kind:  TokenPunctuation,
		Span:  Span{Start: start, End: end},
		Text:  text,
		Value: text,
	})
}

var oneByteStrings [256]string

func init() {
	for i := range oneByteStrings {
		oneByteStrings[i] = string([]byte{byte(i)})
	}
}

func isWhitespaceRune(r rune) bool {
	return r == ' ' || r == '\t' || r == '\n' || r == '\r'
}

func isHexDigit(b byte) bool {
	return b >= '0' && b <= '9' || b >= 'a' && b <= 'f' || b >= 'A' && b <= 'F'
}

func hexValue(b byte) int {
	switch {
	case b >= '0' && b <= '9':
		return int(b - '0')
	case b >= 'a' && b <= 'f':
		return int(b-'a') + 10
	default:
		return int(b-'A') + 10
	}
}

func isASCIILetter(r rune) bool {
	return r >= 'a' && r <= 'z' || r >= 'A' && r <= 'Z'
}

func isASCIIAlphanumeric(r rune) bool {
	return isASCIILetter(r) || r >= '0' && r <= '9'
}

func isUTF8Lead(b byte) bool { return b&0xC0 == 0xC0 }

func isIRIContentRune(r rune) bool {
	if r <= 0x20 {
		return false
	}
	switch r {
	case '<', '>', '"', '{', '}', '|', '^', '`', '\\':
		return false
	default:
		return true
	}
}

func isIRIContentByte(b byte) bool {
	return isIRIContentRune(rune(b))
}

func isWordContinuationRune(r rune) bool {
	if r < 128 {
		return isWordContinuationByte(byte(r))
	}
	return unicode.IsLetter(r) || unicode.IsDigit(r) || unicode.IsMark(r) ||
		r == '·' || r == '‿' || r == '⁀'
}

func isWordContinuationByte(b byte) bool {
	switch b {
	case '_', ':', '.', '-', '%', '0', '1', '2', '3', '4', '5', '6', '7', '8', '9':
		return true
	default:
		return isASCIILetter(rune(b))
	}
}

func isPNLocalEscapeByte(b byte) bool {
	switch b {
	case '_', '.', '-', '~', '!', '$', '&', '\'', '(', ')', '*', '+', ',', ';', '=', '/', '?', '#', '@', '%':
		return true
	default:
		return false
	}
}

func decodeStringEscape(r rune) (rune, bool) {
	switch r {
	case 't':
		return '\t', true
	case 'b':
		return '\b', true
	case 'n':
		return '\n', true
	case 'r':
		return '\r', true
	case 'f':
		return '\f', true
	case '"':
		return '"', true
	case '\'':
		return '\'', true
	case '\\':
		return '\\', true
	default:
		return 0, false
	}
}

func isIntegerText(text string) bool {
	if text == "" {
		return false
	}
	for i := 0; i < len(text); i++ {
		if text[i] < '0' || text[i] > '9' {
			return false
		}
	}
	return true
}
