package kdl

import (
	"errors"
	"fmt"
	"strings"
	"unicode"
	"unicode/utf8"
)

// ErrParserClosed is returned by Feed after Close has completed the document.
var ErrParserClosed = errors.New("kdl parser is closed")

type Option func(*parserConfig)

type parserConfig struct{}

type lexState uint8

const (
	lexNormal lexState = iota
	lexWord
	lexSlash
	lexLineComment
	lexBlockComment
	lexContinuation
	lexHash
	lexStringInit
	lexStringBody
)

type framePhase uint8

const (
	frameBody framePhase = iota
	frameAfterEqual
	frameChildren
	frameAfterChildren
)

type nodeFrame struct {
	id             uint64
	parentID       uint64
	depth          int
	name           string
	position       Position
	end            Position
	typeAnnotation *TypeAnnotation
	phase          framePhase
	bracePosition  Position
	muted          bool
	slashRoot      bool
	childrenMuted  bool
	argCount       int
	properties     []Property
	propertyOrder  []string
}

type pendingEntry struct {
	value Value
}

// Parser is a push-style, byte-at-a-time KDL 2.0 parser. A Parser keeps only
// the nesting stack and the lexical token currently being accumulated.
type Parser struct {
	handler Handler
	config  parserConfig

	pos       Position
	crPending bool
	crlfLF    bool
	chunk     []byte
	index     int

	lex lexState

	word      []byte
	wordStart Position

	slashStart  Position
	slashReturn lexState
	lineReturn  lexState
	blockReturn lexState
	lineInCont  bool

	commentDepth int
	commentPrev  byte

	contStart Position

	hashCount int
	hashStart Position

	init *stringInit
	str  *stringScan

	nodes  []nodeFrame
	nextID uint64

	inType     bool
	typeStart  Position
	typeTarget TargetKind
	typeName   string
	typeRaw    string

	pendingNodeType  *TypeAnnotation
	pendingValueType *TypeAnnotation
	pendingEntry     *pendingEntry
	pendingKey       *pendingEntry

	slashAwait bool
	slashNode  bool
	muteEntry  bool

	err      error
	finished bool
}

// NewParser creates a streaming parser that delivers events to handler.
func NewParser(handler Handler, options ...Option) *Parser {
	parser := &Parser{
		handler: handler,
		pos:     Position{Offset: 0, Line: 1, Column: 1, RuneColumn: 1},
	}
	for _, option := range options {
		option(&parser.config)
	}
	return parser
}

// Feed processes one arbitrary byte slice. Calls may split the input at any
// byte boundary, including inside UTF-8 sequences, comments, strings, and
// multi-character delimiters.
func (p *Parser) Feed(data []byte) error {
	if p.err != nil {
		return p.err
	}
	if p.finished {
		return ErrParserClosed
	}
	for i := 0; i < len(data); i++ {
		if p.lex == lexNormal {
			next, err := p.feedNormalFast(data, i)
			if err != nil {
				p.err = err
				return err
			}
			if next != i {
				i = next - 1
				continue
			}
		}
		b := data[i]
		start := p.pos
		p.crlfLF = p.crPending && b == '\n'
		if p.crPending && b != '\n' {
			p.pos.Line++
			p.pos.Column = 1
			p.pos.RuneColumn = 1
			p.crPending = false
			start = p.pos
		}
		p.chunk = data
		p.index = i
		p.advancePosition(b)
		if err := p.step(b, start); err != nil {
			p.err = err
			return err
		}
	}
	return nil
}

// Close flushes the final lexical state and validates that every construct is
// complete. It must be called after the final Feed.
func (p *Parser) Close() error {
	if p.err != nil {
		return p.err
	}
	if p.finished {
		return nil
	}

	switch p.lex {
	case lexWord:
		if err := p.flushWordEOF(); err != nil {
			p.err = err
			return err
		}
	case lexHash:
		word := strings.Repeat("#", p.hashCount)
		p.word = []byte(word)
		p.wordStart = p.hashStart
		p.lex = lexWord
		if err := p.flushWordEOF(); err != nil {
			p.err = err
			return err
		}
	case lexStringInit:
		if err := p.finishStringInitEOF(); err != nil {
			p.err = err
			return err
		}
	case lexStringBody:
		err := newParseErrorSpan(p.pos, p.str.tokenStart, "unterminated-string",
			"unterminated KDL string")
		p.err = err
		return err
	case lexSlash:
		err := newParseErrorSpan(p.pos, p.slashStart, "invalid-slash", "unexpected end after '/'")
		p.err = err
		return err
	case lexBlockComment:
		err := newParseErrorSpan(p.pos, p.slashStart, "unclosed-comment",
			fmt.Sprintf("unclosed nested block comment (depth %d)", p.commentDepth))
		p.err = err
		return err
	case lexContinuation:
		err := newParseErrorSpan(p.pos, p.contStart, "bad-line-continuation",
			"line continuation must be terminated by a newline")
		p.err = err
		return err
	case lexLineComment, lexNormal:
		p.lex = lexNormal
	}

	if p.slashAwait {
		err := newParseErrorSpan(p.slashStart, p.slashStart, "dangling-slashdash",
			"dangling /- modifier: expected a node, entry, or children block")
		p.err = err
		return err
	}
	if p.inType {
		err := newParseErrorSpan(p.pos, p.typeStart, "unterminated-type",
			"unterminated type annotation")
		p.err = err
		return err
	}
	if p.pendingKey != nil {
		err := newParseError(p.pendingKey.value.Position, "missing-property-value",
			"property requires a value after '='")
		p.err = err
		return err
	}
	if p.pendingEntry != nil {
		if err := p.flushPendingEntry(); err != nil {
			p.err = err
			return err
		}
	}
	if p.pendingValueType != nil {
		err := newParseError(p.pendingValueType.Position, "missing-type-target",
			"type annotation requires a following value")
		p.err = err
		return err
	}
	if p.pendingNodeType != nil {
		err := newParseError(p.pendingNodeType.Position, "missing-node-name",
			"node type annotation requires a node name")
		p.err = err
		return err
	}

	for len(p.nodes) > 0 {
		frame := p.nodes[len(p.nodes)-1]
		switch frame.phase {
		case frameBody, frameAfterChildren:
			p.closeNode(&frame, p.pos)
			p.nodes = p.nodes[:len(p.nodes)-1]
		case frameChildren:
			err := newParseErrorSpan(p.pos, frame.bracePosition, "unclosed-children",
				"unclosed children block: missing '}'")
			p.err = err
			return err
		case frameAfterEqual:
			err := newParseError(frame.position, "missing-property-value",
				"property requires a value after '='")
			p.err = err
			return err
		}
	}

	p.finished = true
	return nil
}

func (p *Parser) advancePosition(b byte) {
	p.pos.Offset++
	p.pos.Column++
	switch b {
	case '\n':
		p.pos.Line++
		p.pos.Column = 1
		p.pos.RuneColumn = 1
		p.crPending = false
	case '\r':
		p.pos.RuneColumn++
		p.crPending = true
	case '\v', '\f':
		p.pos.Line++
		p.pos.Column = 1
		p.pos.RuneColumn = 1
		p.crPending = false
	default:
		if b >= 0x80 {
			if p.index < len(p.chunk) {
				if r, size := utf8.DecodeRune(p.chunk[p.index:]); size > 1 && isKDLNewlineRune(r) {
					p.pos.Line++
					p.pos.Column = 1
					p.pos.RuneColumn = 1
					p.crPending = false
					break
				}
			}
			if b >= 0xC0 {
				p.pos.RuneColumn++
			}
		} else {
			p.pos.RuneColumn++
		}
	}
}

// Write implements io.Writer. A successful Write always consumes all of p;
// call Close after the final write to validate end-of-document state.
func (p *Parser) Write(data []byte) (int, error) {
	if err := p.Feed(data); err != nil {
		return 0, err
	}
	return len(data), nil
}

func (p *Parser) currentRune() (rune, int) {
	if p.index >= len(p.chunk) {
		return utf8.RuneError, 0
	}
	return utf8.DecodeRune(p.chunk[p.index:])
}

func (p *Parser) step(b byte, start Position) error {
	switch p.lex {
	case lexWord:
		return p.wordByte(b, start)
	case lexSlash:
		return p.slashByte(b, start)
	case lexLineComment:
		return p.lineCommentByte(b, start)
	case lexBlockComment:
		return p.blockCommentByte(b, start)
	case lexContinuation:
		return p.continuationByte(b, start)
	case lexHash:
		return p.hashByte(b, start)
	case lexStringInit:
		return p.stringInitByte(b, start)
	case lexStringBody:
		return p.stringBodyByte(b, start)
	default:
		return p.normalByte(b, start)
	}
}

func (p *Parser) normalByte(b byte, start Position) error {
	if b == ' ' || b == '\t' {
		return nil
	}
	if isASCIINewlineByte(b) {
		return p.newline(b, start)
	}
	if b >= 0x80 {
		r, size := p.currentRune()
		if r != utf8.RuneError || size > 1 {
			if isKDLNewlineRune(r) {
				p.pos.Line++
				p.pos.Column = 1
				p.pos.RuneColumn = 1
				return p.newline(b, start)
			}
			if unicode.IsSpace(r) {
				return nil
			}
		}
		return p.beginWord(b, start)
	}
	switch b {
	case '/':
		p.lex = lexSlash
		p.slashStart = start
		p.slashReturn = lexNormal
		p.commentDepth = 0
		p.commentPrev = 0
		return nil
	case '#':
		if err := p.flushPendingEntry(); err != nil {
			return err
		}
		p.noteSlashEntryTarget()
		p.lex = lexHash
		p.hashCount = 1
		p.hashStart = start
		return nil
	case '"':
		if err := p.flushPendingEntry(); err != nil {
			return err
		}
		p.noteSlashEntryTarget()
		p.beginStringInit(0, start, start)
		return nil
	case '(':
		return p.openParen(start)
	case ')':
		return p.closeParen(start)
	case '{':
		return p.openBrace(start)
	case '}':
		return p.closeBrace(start)
	case '=':
		return p.equals(start)
	case ';':
		return p.semicolon(start)
	case '\\':
		p.lex = lexContinuation
		p.contStart = start
		return nil
	case ',', '[', ']':
		return p.failAt(start, "unexpected-byte", fmt.Sprintf("unexpected byte %q", string(b)))
	default:
		return p.beginWord(b, start)
	}
}

func (p *Parser) failAt(at Position, kind, message string) error {
	return newParseError(at, kind, message)
}

func wordContinuationByte(b byte) bool {
	if b >= 0x80 {
		return true
	}
	if b < 0x20 || b == 0x7f {
		return false
	}
	switch b {
	case ' ', '\t', '\n', '\r', '\v', '\f',
		'/', '#', '"', '\\', '(', ')', '{', '}', '[', ']', ';', '=', ',':
		return false
	default:
		return true
	}
}

func (p *Parser) beginWord(b byte, start Position) error {
	if err := p.flushPendingEntry(); err != nil {
		return err
	}
	p.noteSlashEntryTarget()
	p.word = p.word[:0]
	p.wordStart = start
	p.word = append(p.word, b)
	p.lex = lexWord
	return nil
}

func (p *Parser) wordByte(b byte, start Position) error {
	if wordContinuationByte(b) {
		p.word = append(p.word, b)
		return nil
	}
	word := string(p.word)
	wordStart := p.wordStart
	p.word = p.word[:0]
	p.lex = lexNormal
	if err := p.onWord(word, wordStart, start); err != nil {
		return err
	}
	return p.normalByte(b, start)
}

func (p *Parser) flushWordEOF() error {
	if p.lex != lexWord {
		return nil
	}
	word := string(p.word)
	start := p.wordStart
	end := p.pos
	p.word = p.word[:0]
	p.lex = lexNormal
	return p.onWord(word, start, end)
}

func (p *Parser) hashByte(b byte, start Position) error {
	if b == '#' {
		p.hashCount++
		return nil
	}
	if b == '"' {
		p.beginStringInit(p.hashCount, p.hashStart, start)
		return nil
	}
	p.word = p.word[:0]
	for i := 0; i < p.hashCount; i++ {
		p.word = append(p.word, '#')
	}
	p.wordStart = p.hashStart
	p.lex = lexWord
	return p.wordByte(b, start)
}

func (p *Parser) beginStringInit(hashCount int, tokenStart, quoteStart Position) {
	p.init = &stringInit{
		tokenStart: tokenStart,
		hashStart:  tokenStart,
		hashCount:  hashCount,
		quoteRun:   1,
		quoteStart: quoteStart,
		firstEnd:   p.pos,
	}
	p.lex = lexStringInit
}

func (p *Parser) stringInitByte(b byte, start Position) error {
	init := p.init
	if init == nil {
		p.lex = lexNormal
		return p.normalByte(b, start)
	}
	if b == '"' && init.quoteRun < 3 {
		init.quoteRun++
		if init.quoteRun == 2 {
			init.secondEnd = p.pos
		}
		if init.quoteRun == 3 {
			p.str = &stringScan{
				tokenStart:   init.tokenStart,
				bodyBase:     p.pos,
				hashCount:    init.hashCount,
				quoteCount:   3,
				multi:        true,
				rawLiteral:   init.hashCount > 0,
				expectOpenNL: true,
			}
			p.init = nil
			p.lex = lexStringBody
		}
		return nil
	}

	if init.quoteRun == 2 && init.hashCount == 0 {
		value := Value{
			Kind:     ValueString,
			Text:     "",
			Raw:      `""`,
			Position: init.tokenStart,
			End:      init.secondEnd,
		}
		p.init = nil
		p.lex = lexNormal
		if err := p.acceptValueToken(value); err != nil {
			return err
		}
		return p.normalByte(b, start)
	}

	scan := &stringScan{
		tokenStart: init.tokenStart,
		bodyBase:   init.firstEnd,
		hashCount:  init.hashCount,
		quoteCount: 1,
		rawLiteral: init.hashCount > 0,
	}
	if init.quoteRun == 2 {
		scan.raw = append(scan.raw, '"')
	}
	p.str = scan
	p.init = nil
	p.lex = lexStringBody
	return p.stringBodyByte(b, start)
}

func (p *Parser) finishStringInitEOF() error {
	init := p.init
	if init == nil {
		return nil
	}
	if init.quoteRun == 2 && init.hashCount == 0 {
		value := Value{
			Kind:     ValueString,
			Text:     "",
			Raw:      `""`,
			Position: init.tokenStart,
			End:      init.secondEnd,
		}
		p.init = nil
		p.lex = lexNormal
		return p.acceptValueToken(value)
	}
	return newParseErrorSpan(p.pos, init.tokenStart, "unterminated-string", "unterminated KDL string")
}

func (p *Parser) stringBodyByte(b byte, start Position) error {
	s := p.str
	if s == nil {
		p.lex = lexNormal
		return p.normalByte(b, start)
	}
	if s.expectOpenNL {
		valid := isASCIINewlineByte(b)
		if !valid && b >= 0x80 {
			r, _ := p.currentRune()
			valid = isKDLNewlineRune(r)
		}
		if !valid {
			return newParseError(start, "bad-multiline-open",
				"multi-line string opening quotes must be immediately followed by a newline")
		}
		s.expectOpenNL = false
		s.raw = append(s.raw, b)
		return nil
	}

	escapedQuote := false
	if !s.rawLiteral {
		if s.escapePending {
			s.escapePending = false
			escapedQuote = true
		} else if b == '\\' {
			s.escapePending = true
		}
	}
	s.raw = append(s.raw, b)

	if b == '"' && !escapedQuote {
		if !s.inCandidate {
			s.inCandidate = true
			s.quoteRun = 1
			s.hashRun = 0
			s.candidateLen = len(s.raw) - 1
			if s.quoteCount == 1 && s.hashCount == 0 {
				return p.completeString(s, s.candidateLen, start)
			}
			return nil
		}
		if s.quoteRun < s.quoteCount {
			s.quoteRun++
			if s.quoteRun == s.quoteCount && s.hashCount == 0 {
				return p.completeString(s, s.candidateLen, start)
			}
			return nil
		}
		s.resetCandidate()
		s.inCandidate = true
		s.quoteRun = 1
		s.hashRun = 0
		s.candidateLen = len(s.raw) - 1
		return nil
	}

	if s.inCandidate {
		if s.quoteRun < s.quoteCount {
			s.resetCandidate()
			return nil
		}
		if b == '#' {
			s.hashRun++
			if s.hashRun == s.hashCount {
				return p.completeString(s, s.candidateLen, start)
			}
			return nil
		}
		s.resetCandidate()
	}
	return nil
}

func (s *stringScan) resetCandidate() {
	s.inCandidate = false
	s.quoteRun = 0
	s.hashRun = 0
	s.candidateLen = 0
}

func (p *Parser) completeString(s *stringScan, candidateLen int, closeStart Position) error {
	body := s.raw[:candidateLen]
	mapPosition := func(rawIndex int) Position {
		return positionWithinRaw(s.bodyBase, s.raw, rawIndex)
	}
	var decoded string
	if s.rawLiteral {
		if s.multi {
			dedented, _, parseErr := dedentMultiLine(body, mapPosition, false)
			if parseErr != nil {
				return parseErr
			}
			decoded = string(dedented)
		} else {
			decoded = string(body)
		}
	} else if s.multi {
		dedented, outputMap, parseErr := dedentMultiLine(body, mapPosition, true)
		if parseErr != nil {
			return parseErr
		}
		decoded, parseErr = decodeEscapesMapped(dedented, outputMap, mapPosition)
		if parseErr != nil {
			return parseErr
		}
	} else {
		identity := make([]int, len(body))
		for i := range identity {
			identity[i] = i
		}
		var parseErr *ParseError
		decoded, parseErr = decodeEscapesMapped(body, identity, mapPosition)
		if parseErr != nil {
			return parseErr
		}
	}
	value := Value{
		Kind:     ValueString,
		Text:     decoded,
		Raw:      string(body),
		Position: s.tokenStart,
		End:      p.pos,
	}
	p.str = nil
	p.lex = lexNormal
	return p.acceptValueToken(value)
}

func (p *Parser) slashByte(b byte, start Position) error {
	switch b {
	case '/':
		p.lex = lexLineComment
		p.lineReturn = p.slashReturn
		p.lineInCont = p.slashReturn == lexContinuation
		return nil
	case '*':
		p.lex = lexBlockComment
		p.blockReturn = p.slashReturn
		p.commentDepth = 1
		p.commentPrev = 0
		return nil
	case '-':
		p.lex = lexNormal
		return p.handleSlashDash(start)
	default:
		return newParseError(p.slashStart, "invalid-slash",
			"unexpected '/' sequence; expected '//', '/*', or '/-'")
	}
}

func (p *Parser) lineCommentByte(b byte, start Position) error {
	if isASCIINewlineByte(b) {
		if p.lineInCont {
			p.lex = lexNormal
			return nil
		}
		err := p.newline(b, start)
		p.lex = lexNormal
		return err
	}
	if b >= 0x80 {
		r, _ := p.currentRune()
		if isKDLNewlineRune(r) {
			if p.lineInCont {
				p.lex = lexNormal
				return nil
			}
			err := p.newline(b, start)
			p.lex = lexNormal
			return err
		}
	}
	return nil
}

func (p *Parser) blockCommentByte(b byte, start Position) error {
	if p.commentPrev == '*' && b == '/' {
		p.commentDepth--
		p.commentPrev = 0
		if p.commentDepth == 0 {
			p.lex = p.blockReturn
			if p.lex == lexSlash {
				p.lex = lexNormal
			}
		}
		return nil
	}
	if p.commentPrev == '/' && b == '*' {
		p.commentDepth++
		p.commentPrev = 0
		return nil
	}
	p.commentPrev = b
	return nil
}

func (p *Parser) continuationByte(b byte, start Position) error {
	if b == ' ' || b == '\t' {
		return nil
	}
	if b == '/' {
		p.slashReturn = lexContinuation
		p.slashStart = start
		p.commentDepth = 0
		p.commentPrev = 0
		p.lex = lexSlash
		return nil
	}
	if isASCIINewlineByte(b) {
		p.lex = lexNormal
		return nil
	}
	if b >= 0x80 {
		r, _ := p.currentRune()
		if unicode.IsSpace(r) || isKDLNewlineRune(r) {
			if isKDLNewlineRune(r) {
				p.lex = lexNormal
			}
			return nil
		}
	}
	return newParseError(start, "bad-line-continuation",
		"invalid line continuation: '\\' may be followed only by whitespace, comments, and a newline")
}

func (p *Parser) handleSlashDash(dashPosition Position) error {
	if err := p.flushPendingEntry(); err != nil {
		return err
	}
	if p.inType {
		return newParseError(p.slashStart, "invalid-slashdash", "/- is not allowed inside a type annotation")
	}
	frame := p.currentFrame()
	if p.atNodeList() {
		p.slashAwait = true
		p.slashNode = true
		return nil
	}
	if frame != nil && frame.phase == frameBody {
		p.slashAwait = true
		return nil
	}
	return newParseError(p.slashStart, "dangling-slashdash",
		"/- must prefix a node, a positional argument or property, or a children block")
}

func (p *Parser) noteSlashEntryTarget() {
	if !p.slashAwait {
		return
	}
	p.slashAwait = false
	if frame := p.currentFrame(); frame != nil && frame.phase == frameBody {
		p.muteEntry = true
	}
}

func (p *Parser) currentFrame() *nodeFrame {
	if len(p.nodes) == 0 {
		return nil
	}
	return &p.nodes[len(p.nodes)-1]
}

func (p *Parser) atNodeList() bool {
	frame := p.currentFrame()
	return frame == nil || frame.phase == frameChildren
}

func (p *Parser) eventsSuppressed() bool {
	if p.muteEntry || p.slashNode {
		return true
	}
	for _, frame := range p.nodes {
		if frame.muted || frame.childrenMuted {
			return true
		}
	}
	return false
}

func (p *Parser) onWord(word string, start, end Position) error {
	if p.inType {
		p.typeName = word
		if p.typeRaw == "" {
			p.typeRaw = word
		}
		return nil
	}
	if p.atNodeList() {
		if strings.HasPrefix(word, "#") {
			return newParseError(start, "invalid-node-name", "node names cannot start with '#' unless quoted")
		}
		return p.startNode(word, word, start, end)
	}
	value, err := classifyEntryWord(word, start, end)
	if err != nil {
		return err
	}
	return p.storeOrCompleteValue(value)
}

func (p *Parser) acceptValueToken(value Value) error {
	if p.inType {
		p.typeName = value.Text
		p.typeRaw = value.Raw
		return nil
	}
	return p.storeOrCompleteValue(value)
}

func (p *Parser) startNode(name, rawName string, start, end Position) error {
	p.noteSlashEntryTarget()
	parent := p.currentFrame()
	frame := nodeFrame{
		id:             p.nextID + 1,
		name:           name,
		position:       start,
		end:            end,
		typeAnnotation: p.pendingNodeType,
		phase:          frameBody,
	}
	p.nextID++
	if p.pendingNodeType != nil {
		p.pendingNodeType = nil
	}
	if parent != nil {
		if parent.phase != frameChildren {
			return newParseError(start, "unexpected-node", "node appears outside a children block")
		}
		frame.parentID = parent.id
		frame.depth = parent.depth + 1
	} else {
		frame.depth = 1
	}
	frame.muted = p.slashNode || p.frameSubtreeMuted(parent)
	if p.slashNode && p.slashAwait == false {
		frame.slashRoot = true
	}
	// The slash await is cleared by noteSlashEntryTarget for word targets.
	if p.slashNode {
		frame.slashRoot = true
	}
	p.nodes = append(p.nodes, frame)
	frame = p.nodes[len(p.nodes)-1]

	if !frame.muted && p.handler != nil {
		info := NodeInfo{
			ID: frame.id, ParentID: frame.parentID, Depth: frame.depth,
			Name: frame.name, NameRaw: rawName, Type: frame.typeAnnotation,
			Position: frame.position, End: frame.end,
		}
		p.handler(Event{Kind: EventNodeStart, Position: start, End: end,
			Depth: frame.depth, NodeID: frame.id, ParentID: frame.parentID,
			Type: frame.typeAnnotation, Node: info})
	}
	return nil
}

func (p *Parser) frameSubtreeMuted(parent *nodeFrame) bool {
	for _, frame := range p.nodes {
		if frame.muted || frame.childrenMuted {
			return true
		}
	}
	return false
}

func (p *Parser) storeOrCompleteValue(value Value) error {
	frame := p.currentFrame()
	if frame == nil {
		return newParseError(value.Position, "unexpected-value", "value outside a node")
	}
	if frame.phase == frameAfterEqual && p.pendingKey != nil {
		return p.completeProperty(value)
	}
	p.pendingEntry = &pendingEntry{value: value}
	return nil
}

func (p *Parser) flushPendingEntry() error {
	if p.pendingEntry == nil {
		return nil
	}
	entry := p.pendingEntry
	p.pendingEntry = nil
	return p.emitArgument(entry.value, p.pendingValueType)
}

func (p *Parser) emitArgument(value Value, typeAnnotation *TypeAnnotation) error {
	frame := p.currentFrame()
	if frame == nil {
		return newParseError(value.Position, "unexpected-argument", "argument outside a node")
	}
	if p.eventsSuppressed() {
		// Slashdash-discarded entries do not occupy an emitted argument index.
		p.muteEntry = false
		p.pendingValueType = nil
		return nil
	}
	if p.handler == nil {
		p.pendingValueType = nil
		return nil
	}
	index := frame.argCount
	frame.argCount++
	argument := Argument{Index: index, Value: value, Type: typeAnnotation}
	event := Event{
		Kind: EventArgument, Position: value.Position, End: value.End,
		Depth: frame.depth, NodeID: frame.id, ParentID: frame.parentID,
		Argument: argument, Type: typeAnnotation,
	}
	if p.handler != nil {
		p.handler(event)
	}
	p.pendingValueType = nil
	p.muteEntry = false
	return nil
}

func (p *Parser) equals(start Position) error {
	if p.inType {
		return newParseError(start, "unexpected-equals", "'=' is not allowed inside a type annotation")
	}
	frame := p.currentFrame()
	if frame == nil || frame.phase != frameBody {
		return newParseError(start, "unexpected-equals", "'=' must follow a property key")
	}
	if p.pendingEntry == nil {
		return newParseError(start, "missing-property-key", "expected property key before '='")
	}
	keyValue := p.pendingEntry.value
	if keyValue.Kind != ValueString {
		return newParseError(keyValue.Position, "invalid-property-key",
			"property key must be a bare identifier or quoted/raw string")
	}
	p.pendingKey = p.pendingEntry
	p.pendingEntry = nil
	frame.phase = frameAfterEqual
	return nil
}

func (p *Parser) completeProperty(value Value) error {
	keyEntry := p.pendingKey
	p.pendingKey = nil
	frame := p.currentFrame()
	if frame == nil {
		return newParseError(value.Position, "unexpected-property", "property outside a node")
	}
	frame.phase = frameBody
	key := keyEntry.value.Text
	suppressed := p.eventsSuppressed()
	occurrence := 1
	replaces := false
	var record *Property
	if !suppressed {
		for i := range frame.properties {
			if frame.properties[i].Key == key {
				record = &frame.properties[i]
				break
			}
		}
		if record == nil {
			frame.propertyOrder = append(frame.propertyOrder, key)
			frame.properties = append(frame.properties, Property{
				Key: key, KeyRaw: keyEntry.value.Raw, Value: value,
				Type: p.pendingValueType, Occurrence: 1,
			})
			record = &frame.properties[len(frame.properties)-1]
		} else {
			record.Occurrence++
			record.Value = value
			record.Type = p.pendingValueType
			occurrence = record.Occurrence
			replaces = true
		}
	}
	property := Property{
		Key: key, KeyRaw: keyEntry.value.Raw, Value: value,
		Type: p.pendingValueType, Occurrence: occurrence, Replaces: replaces,
	}
	event := Event{
		Kind: EventProperty, Position: keyEntry.value.Position, End: value.End,
		Depth: frame.depth, NodeID: frame.id, ParentID: frame.parentID,
		Property: property, Type: p.pendingValueType,
	}
	if !suppressed && p.handler != nil {
		p.handler(event)
	}
	p.pendingValueType = nil
	p.muteEntry = false
	return nil
}

func (p *Parser) openParen(start Position) error {
	if err := p.flushPendingEntry(); err != nil {
		return err
	}
	if p.inType {
		return newParseError(start, "nested-type", "nested type annotations are not allowed")
	}
	target := TargetValue
	if p.atNodeList() {
		target = TargetNode
	} else {
		frame := p.currentFrame()
		if frame == nil || (frame.phase != frameBody && frame.phase != frameAfterEqual) {
			return newParseError(start, "unexpected-type", "unexpected '('")
		}
	}
	p.noteSlashEntryTarget()
	p.inType = true
	p.typeStart = start
	p.typeTarget = target
	p.typeName = ""
	p.typeRaw = ""
	return nil
}

func (p *Parser) closeParen(start Position) error {
	if !p.inType {
		return newParseError(start, "unexpected-paren", "unexpected ')'")
	}
	if p.typeName == "" {
		return newParseError(p.typeStart, "empty-type", "type annotation requires a name")
	}
	annotation := &TypeAnnotation{
		Name: p.typeName, Raw: p.typeRaw, Target: p.typeTarget,
		Position: p.typeStart, End: p.pos,
	}
	if !p.eventsSuppressed() && p.handler != nil {
		p.handler(Event{Kind: EventType, Position: p.typeStart, End: p.pos,
			Depth: p.currentDepth(), NodeID: p.currentNodeID(), Type: annotation})
	}
	if p.typeTarget == TargetNode {
		p.pendingNodeType = annotation
	} else {
		p.pendingValueType = annotation
	}
	p.inType = false
	return nil
}

func (p *Parser) currentDepth() int {
	if frame := p.currentFrame(); frame != nil {
		return frame.depth
	}
	return 0
}

func (p *Parser) currentNodeID() uint64 {
	if frame := p.currentFrame(); frame != nil {
		return frame.id
	}
	return 0
}

func (p *Parser) openBrace(start Position) error {
	if p.slashAwait {
		frame := p.currentFrame()
		if frame != nil && frame.phase == frameBody {
			frame.childrenMuted = true
			frame.phase = frameChildren
			frame.bracePosition = start
			p.slashAwait = false
			return nil
		}
		return newParseError(p.slashStart, "dangling-slashdash",
			"/- children block must follow a node")
	}
	if err := p.flushPendingEntry(); err != nil {
		return err
	}
	if p.pendingKey != nil {
		return newParseError(p.pendingKey.value.Position, "missing-property-value",
			"property requires a value before '{'")
	}
	if p.inType {
		return newParseError(start, "unexpected-brace", "'{' is not allowed inside a type annotation")
	}
	frame := p.currentFrame()
	if frame == nil || frame.phase != frameBody {
		return newParseError(start, "unexpected-brace", "'{' starts a children block but no node is active")
	}
	frame.phase = frameChildren
	frame.bracePosition = start
	return nil
}

func (p *Parser) closeBrace(start Position) error {
	if p.slashAwait {
		return newParseError(p.slashStart, "dangling-slashdash",
			"dangling /- modifier before '}'")
	}
	if p.pendingKey != nil {
		return newParseError(p.pendingKey.value.Position, "missing-property-value",
			"property requires a value after '='")
	}
	if p.pendingEntry != nil {
		if err := p.flushPendingEntry(); err != nil {
			return err
		}
	}
	if p.pendingValueType != nil {
		return newParseError(p.pendingValueType.Position, "missing-type-target",
			"type annotation requires a following value")
	}
	if p.inType {
		return newParseError(start, "unterminated-type", "type annotation was not closed with ')'")
	}
	frame := p.currentFrame()
	if frame == nil {
		return newParseError(start, "unmatched-brace", "unexpected '}'")
	}
	switch frame.phase {
	case frameBody, frameAfterChildren:
		p.closeNode(frame, start)
		p.nodes = p.nodes[:len(p.nodes)-1]
		parent := p.currentFrame()
		if parent == nil || parent.phase != frameChildren {
			return newParseError(start, "unmatched-brace", "unexpected '}'")
		}
		parent.phase = frameAfterChildren
		parent.childrenMuted = false
	case frameChildren:
		frame.phase = frameAfterChildren
		frame.childrenMuted = false
	case frameAfterEqual:
		return newParseError(frame.position, "missing-property-value", "property requires a value")
	}
	return nil
}

func (p *Parser) newline(b byte, start Position) error {
	if p.crlfLF {
		return nil
	}
	if p.slashAwait {
		return newParseError(p.slashStart, "dangling-slashdash",
			"dangling /- modifier: expected a node, entry, or children block before newline")
	}
	if p.inType {
		return nil
	}
	if p.pendingKey != nil {
		return newParseError(p.pendingKey.value.Position, "missing-property-value",
			"property requires a value after '='")
	}
	if p.pendingEntry != nil {
		if err := p.flushPendingEntry(); err != nil {
			return err
		}
	}
	frame := p.currentFrame()
	if frame == nil {
		return nil
	}
	switch frame.phase {
	case frameBody, frameAfterChildren:
		p.closeNode(frame, start)
		p.nodes = p.nodes[:len(p.nodes)-1]
		if frame.slashRoot {
			p.slashNode = false
		}
	case frameChildren:
		// Blank/separator newline inside a children block.
	case frameAfterEqual:
		return newParseError(frame.position, "missing-property-value", "property requires a value")
	}
	return nil
}

func (p *Parser) semicolon(start Position) error {
	if p.slashAwait {
		return newParseError(p.slashStart, "dangling-slashdash",
			"dangling /- modifier before ';'")
	}
	if p.inType {
		return newParseError(start, "unexpected-semicolon", "unexpected ';' inside type annotation")
	}
	if p.pendingKey != nil {
		return newParseError(p.pendingKey.value.Position, "missing-property-value",
			"property requires a value after '='")
	}
	if p.pendingEntry != nil {
		if err := p.flushPendingEntry(); err != nil {
			return err
		}
	}
	frame := p.currentFrame()
	if frame == nil || frame.phase == frameChildren {
		return nil
	}
	if frame.phase == frameBody || frame.phase == frameAfterChildren {
		p.closeNode(frame, start)
		p.nodes = p.nodes[:len(p.nodes)-1]
		if frame.slashRoot {
			p.slashNode = false
		}
		return nil
	}
	return newParseError(start, "unexpected-semicolon", "unexpected ';'")
}

func (p *Parser) closeNode(frame *nodeFrame, end Position) {
	if p.handler == nil || frame.muted {
		return
	}
	info := NodeEndInfo{
		ID: frame.id, Depth: frame.depth, Name: frame.name,
		Position: end, End: p.pos,
		Properties: frame.properties, PropertyOrder: frame.propertyOrder,
	}
	p.handler(Event{Kind: EventNodeEnd, Position: end, End: p.pos,
		Depth: frame.depth, NodeID: frame.id, ParentID: frame.parentID, NodeEnd: info})
}
