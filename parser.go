package toml

import (
	"errors"
	"io"
	"unsafe"
)

// Handler receives events as soon as they are complete. Returning an error
// stops parsing and is returned unchanged by Feed or ParseReader.
type Handler func(Event) error

// EventHandler is a zero-copy synchronous callback. The pointed-to Event,
// including its slices, is valid only until the callback returns. Copy the
// Event and any slices that must be retained.
type EventHandler func(*Event) error

// Parser is an incremental TOML 1.0.0 parser. Feed accepts chunks of any size
// and slice boundaries, including zero-length chunks.
type Parser struct {
	handler      Handler
	eventHandler EventHandler
	eventScratch Event
	zeroCopy     bool
	fastKeyPath  []string
	fastFull     []string
	out          []Event
	err          error
	closed       bool

	line   int
	col    int
	offset int64

	mode uint8

	utf8Need  int
	utf8Pos   Position
	utf8Lead  byte
	utf8First bool

	root *node
	cur  *node

	curPath    []string
	curIndexes []int

	keyPath   []string
	keyBuf    []byte
	keyAppend []byte
	keyBlocks [][]byte
	keyPos    Position
	keyStart  Position

	pendingPath []string
	pendingPos  Position

	headerPos    Position
	headerArray  bool
	keyPurpose   uint8
	commentAfter uint8

	crsaved Position

	valuePos Position
	token    []byte

	strBuf  []byte
	strBase uint8
	escBase uint8
	escPos  Position
	escNeed int
	escVal  uint32
	quoteCh byte
	quoteN  int

	frames []frame
}

type frameKind uint8

const (
	frameArray frameKind = iota + 1
	frameInline
)

type frame struct {
	kind  frameKind
	array []Value
	table *valueNode

	path     []string
	pos      Position
	valuePos Position
}

// NewParser returns an empty parser. It may be reused only while it has not
// returned an error.
func NewParser() *Parser {
	p := &Parser{line: 1, col: 1, mode: modeTopStart}
	p.root = newTableNode(false)
	p.cur = p.root
	return p
}

// SetHandler installs a synchronous event handler. When a handler is set,
// Feed and Close do not accumulate events in their returned slices.
func (p *Parser) SetHandler(h Handler) {
	p.handler = h
	p.eventHandler = nil
	p.zeroCopy = false
}

// SetEventHandler installs a zero-copy callback. It takes precedence over SetHandler.
func (p *Parser) SetEventHandler(h EventHandler) {
	p.eventHandler = h
	p.handler = nil
	p.zeroCopy = true
}

// Feed consumes one byte chunk. It returns all events completed by this
// chunk. On the first syntax error, parsing stops permanently and the same
// error is returned by later calls.
func (p *Parser) Feed(chunk []byte) ([]Event, error) {
	if p.err != nil {
		return nil, p.err
	}
	if p.closed {
		p.err = &ParseError{Position: p.pos(), Message: "parser is closed"}
		return nil, p.err
	}
	if p.offset == 0 && p.root.children.m == nil && len(chunk) > 0 {
		sample := len(chunk)
		if sample > 64*1024 {
			sample = 64 * 1024
		}
		assignments := 0
		for _, b := range chunk[:sample] {
			if b == '=' {
				assignments++
			}
		}
		if len(chunk) > sample && assignments != 0 {
			assignments = assignments * len(chunk) / sample
		}
		if assignments > 1<<20 {
			assignments = 1 << 20
		}
		if assignments > 0 {
			p.root.children.reserve(assignments + assignments/8 + 8)
		}
	}
	p.out = nil
	for i := 0; i < len(chunk); {
		if p.fastRun(chunk, &i) {
			continue
		}
		consumed, err := p.step(chunk[i])
		if err != nil {
			p.err = err
			return p.returnEvents(), err
		}
		if consumed {
			i++
		}
		// The byte was not consumed because a transition must reprocess it.
	}
	return p.returnEvents(), nil
}

func (p *Parser) consumeASCIINoNL(n int) {
	p.offset += int64(n)
	p.col += n
}

func (p *Parser) internKey(key []byte) string {
	if len(key) == 0 {
		return ""
	}
	if cap(p.keyAppend)-len(p.keyAppend) < len(key) {
		if len(p.keyAppend) != 0 {
			p.keyBlocks = append(p.keyBlocks, p.keyAppend)
		}
		size := 32 * 1024
		if len(key) > size {
			size = len(key)
		}
		p.keyAppend = make([]byte, 0, size)
	}
	start := len(p.keyAppend)
	p.keyAppend = append(p.keyAppend, key...)
	return unsafe.String(unsafe.SliceData(p.keyAppend[start:]), len(key))
}

func retireBuffer(buffer []byte) []byte {
	if cap(buffer) > 64*1024 {
		return nil
	}
	return buffer[:0]
}

func (p *Parser) fastRun(chunk []byte, index *int) bool {
	i := *index
	b := chunk[i]
	if b >= 0x80 || p.utf8Need != 0 {
		return false
	}
	switch p.mode {
	case modeBareKey:
		return p.fastBareKey(chunk, index)
	case modeStrBasic:
		return p.fastStringRun(chunk, index, '"', true)
	case modeStrLiteral:
		return p.fastStringRun(chunk, index, '\'', false)
	case modeMLBasic:
		return p.fastMultilineRun(chunk, index, '"', true)
	case modeMLLiteral:
		return p.fastMultilineRun(chunk, index, '\'', false)
	case modeToken:
		return p.fastTokenRun(chunk, index)
	case modeComment:
		return p.fastCommentRun(chunk, index)
	case modeTopStart, modeTopSpace, modeKeyAfter, modeArrayStart,
		modeArrayAfterValue, modeArrayAfterComma, modeInlineStart,
		modeInlineAfterValue, modeInlineAfterComma:
		return p.fastSpaceRun(chunk, index)
	default:
		return false
	}
}

func (p *Parser) fastBareKey(chunk []byte, index *int) bool {
	i := *index
	if !bareKeyByte(chunk[i]) {
		return false
	}
	j := i + 1
	for j < len(chunk) && bareKeyByte(chunk[j]) {
		j++
	}
	p.keyBuf = append(p.keyBuf, chunk[i:j]...)
	p.consumeASCIINoNL(j - i)
	*index = j
	return true
}

func (p *Parser) fastStringRun(chunk []byte, index *int, quote byte, escape bool) bool {
	i := *index
	b := chunk[i]
	if b == quote || escape && b == '\\' || b < 0x20 || b == 0x7F {
		return false
	}
	j := i + 1
	for j < len(chunk) {
		c := chunk[j]
		if c == quote || escape && c == '\\' || c < 0x20 || c == 0x7F || c >= 0x80 {
			break
		}
		j++
	}
	p.strBuf = append(p.strBuf, chunk[i:j]...)
	p.consumeASCIINoNL(j - i)
	*index = j
	return true
}

func (p *Parser) fastMultilineRun(chunk []byte, index *int, quote byte, escape bool) bool {
	i := *index
	b := chunk[i]
	if b == quote || escape && b == '\\' || b == '\n' || b == '\r' || b < 0x20 || b == 0x7F {
		return false
	}
	j := i + 1
	for j < len(chunk) {
		c := chunk[j]
		if c == quote || escape && c == '\\' || c == '\n' || c == '\r' || c < 0x20 || c == 0x7F || c >= 0x80 {
			break
		}
		j++
	}
	p.strBuf = append(p.strBuf, chunk[i:j]...)
	p.consumeASCIINoNL(j - i)
	*index = j
	return true
}

func (p *Parser) fastTokenRun(chunk []byte, index *int) bool {
	i := *index
	if tokenDelimiter(chunk[i]) || chunk[i] < 0x20 || chunk[i] == 0x7F {
		return false
	}
	j := i + 1
	for j < len(chunk) {
		c := chunk[j]
		if tokenDelimiter(c) || c < 0x20 || c == 0x7F || c >= 0x80 {
			break
		}
		j++
	}
	p.token = append(p.token, chunk[i:j]...)
	p.consumeASCIINoNL(j - i)
	*index = j
	return true
}

func (p *Parser) fastCommentRun(chunk []byte, index *int) bool {
	i := *index
	b := chunk[i]
	if b == '\n' || b == '\r' || b < 0x20 && b != '\t' || b == 0x7F {
		return false
	}
	j := i + 1
	for j < len(chunk) {
		c := chunk[j]
		if c == '\n' || c == '\r' || c < 0x20 && c != '\t' || c == 0x7F || c >= 0x80 {
			break
		}
		j++
	}
	p.consumeASCIINoNL(j - i)
	*index = j
	return true
}

func (p *Parser) fastSpaceRun(chunk []byte, index *int) bool {
	i := *index
	b := chunk[i]
	if b != ' ' && b != '\t' {
		return false
	}
	j := i + 1
	for j < len(chunk) && (chunk[j] == ' ' || chunk[j] == '\t') {
		j++
	}
	p.consumeASCIINoNL(j - i)
	*index = j
	return true
}

func tokenDelimiter(b byte) bool {
	switch b {
	case ' ', '\t', '\n', '\r', '#', ',', ']', '}':
		return true
	default:
		return false
	}
}

// Close finishes the input stream. It is valid only at a top-level expression
// boundary or after a complete value.
func (p *Parser) Close() ([]Event, error) {
	if p.err != nil {
		return nil, p.err
	}
	if p.closed {
		return nil, nil
	}
	p.out = nil
	if p.utf8Need != 0 {
		p.closed = true
		return p.fail(&ParseError{Position: p.utf8Pos, Message: "invalid UTF-8: incomplete sequence"})
	}
	for {
		switch p.mode {
		case modeTopStart, modeTopSpace:
			p.closed = true
			return p.returnEvents(), nil
		case modeComment:
			if p.commentAfter == modeTopStart {
				p.mode = modeTopStart
				continue
			}
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "unterminated comment"})
		case modeToken, modeTokenDateSpace:
			if err := p.finishToken(); err != nil {
				p.closed = true
				return p.returnEvents(), err
			}
			continue
		case modeStrThirdDouble:
			if err := p.closeCurrentString(); err != nil {
				p.closed = true
				return p.returnEvents(), err
			}
			continue
		case modeStrThirdSingle:
			if err := p.closeCurrentString(); err != nil {
				p.closed = true
				return p.returnEvents(), err
			}
			continue
		case modeBareKey:
			if _, err := p.stepBareKey(0); err != nil {
				p.closed = true
				return p.returnEvents(), err
			}
			continue
		case modeMLQuote:
			if p.quoteN >= 3 {
				if err := p.closeMultilineQuotes(); err != nil {
					p.closed = true
					return p.returnEvents(), err
				}
				continue
			}
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "unterminated multi-line string"})
		case modeStrOpenDouble, modeStrOpenSingle, modeStrBasic, modeStrLiteral,
			modeMLStart, modeMLBasic, modeMLLiteral, modeStrBasicEscape, modeEscTrim:
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "unterminated string"})
		case modeTopCR, modeCommentCR, modeArrayStartCR, modeArrayAfterCR,
			modeArrayCommaCR, modeMLStartCR, modeMLCR, modeEscCR:
			p.closed = true
			return p.fail(&ParseError{Position: p.crsaved, Message: "bare carriage return"})
		case modeEscTrimCheck:
			p.closed = true
			return p.fail(&ParseError{Position: p.escPos, Message: "escaped whitespace must end with a newline"})
		case modeStrUnicodeEscape:
			p.closed = true
			return p.fail(&ParseError{Position: p.escPos, Message: "incomplete Unicode escape"})
		case modeValueStart:
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "expected a value"})
		case modeKeyBasic, modeKeyLiteral:
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "unterminated quoted key"})
		case modeKeyStart, modeHeaderKeyStart, modeHeaderOpen:
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "incomplete table header or key"})
		case modeHeaderArrayClose:
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "expected closing ]] for array table"})
		case modeKeyAfter:
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "incomplete key or table header"})
		case modeArrayStart, modeArrayAfterValue, modeArrayAfterComma,
			modeArrayStartCR, modeArrayAfterCR, modeArrayCommaCR:
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "unterminated array"})
		case modeInlineStart, modeInlineAfterValue, modeInlineAfterComma:
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "unterminated inline table"})
		default:
			p.closed = true
			return p.fail(&ParseError{Position: p.pos(), Message: "unexpected end of input"})
		}
	}
}

func (p *Parser) returnEvents() []Event {
	if p.handler == nil && p.eventHandler == nil {
		return p.out
	}
	return nil
}

func (p *Parser) fail(e *ParseError) ([]Event, error) {
	p.err = e
	return p.returnEvents(), e
}

func (p *Parser) emit(ev Event) error {
	if p.eventHandler != nil {
		p.eventScratch = ev
		return p.eventHandler(&p.eventScratch)
	}
	if p.handler != nil {
		return p.handler(ev)
	}
	p.out = append(p.out, ev)
	return nil
}

func (p *Parser) pos() Position {
	return Position{Offset: p.offset, Line: p.line, Column: p.col}
}

func (p *Parser) consume(b byte) (Position, error) {
	pos := Position{Offset: p.offset, Line: p.line, Column: p.col}
	if b < 0x80 {
		if p.utf8Need != 0 {
			return pos, &ParseError{Position: pos, Message: "invalid UTF-8 sequence"}
		}
	} else if err := p.checkUTF8Byte(b, pos); err != nil {
		return pos, err
	}
	p.offset++
	if b == '\n' {
		p.line++
		p.col = 1
	} else {
		p.col++
	}
	return pos, nil
}

func (p *Parser) checkUTF8Byte(b byte, pos Position) error {
	if p.utf8Need == 0 {
		switch {
		case b == 0xC2 || b == 0xDF:
			p.utf8Need, p.utf8Pos, p.utf8Lead, p.utf8First = 1, pos, b, true
		case b >= 0xE0 && b <= 0xEF:
			p.utf8Need, p.utf8Pos, p.utf8Lead, p.utf8First = 2, pos, b, true
		case b >= 0xF0 && b <= 0xF4:
			p.utf8Need, p.utf8Pos, p.utf8Lead, p.utf8First = 3, pos, b, true
		default:
			return &ParseError{Position: pos, Message: "invalid UTF-8 leading byte"}
		}
		return nil
	}
	// The leading-byte ranges are enforced strictly enough to exclude
	// overlong encodings, surrogates, and values above U+10FFFF.
	lo, hi := byte(0x80), byte(0xBF)
	if p.utf8First {
		switch p.utf8Lead {
		case 0xE0:
			lo = 0xA0
		case 0xED:
			hi = 0x9F
		case 0xF0:
			lo = 0x90
		case 0xF4:
			hi = 0x8F
		}
	}
	if b < lo || b > hi {
		return &ParseError{Position: pos, Message: "invalid UTF-8 continuation byte"}
	}
	p.utf8Need--
	p.utf8First = false
	if p.utf8Need == 0 {
		p.utf8Pos = Position{}
	}
	return nil
}

func (p *Parser) step(b byte) (bool, error) {
	switch p.mode {
	case modeTopStart:
		return p.stepTopStart(b)
	case modeTopSpace:
		return p.stepTopSpace(b)
	case modeTopCR:
		return p.stepTopCR(b)
	case modeComment:
		return p.stepComment(b)
	case modeCommentCR:
		return p.stepCommentCR(b)
	case modeHeaderOpen:
		return p.stepHeaderOpen(b)
	case modeHeaderKeyStart:
		return p.stepHeaderKeyStart(b)
	case modeHeaderArrayClose:
		return p.stepHeaderArrayClose(b)
	case modeKeyStart:
		return p.stepKeyStart(b)
	case modeBareKey:
		return p.stepBareKey(b)
	case modeKeyAfter:
		return p.stepKeyAfter(b)
	case modeKeyBasic:
		return p.stepKeyBasic(b)
	case modeKeyLiteral:
		return p.stepKeyLiteral(b)
	case modeValueStart:
		return p.stepValueStart(b)
	case modeToken:
		return p.stepToken(b)
	case modeTokenDateSpace:
		return p.stepTokenDateSpace(b)
	case modeStrOpenDouble:
		return p.stepStrOpenDouble(b)
	case modeStrThirdDouble:
		return p.stepStrThirdDouble(b)
	case modeStrOpenSingle:
		return p.stepStrOpenSingle(b)
	case modeStrThirdSingle:
		return p.stepStrThirdSingle(b)
	case modeStrBasic:
		return p.stepStrBasic(b)
	case modeStrLiteral:
		return p.stepStrLiteral(b)
	case modeStrBasicEscape:
		return p.stepStrBasicEscape(b)
	case modeStrUnicodeEscape:
		return p.stepStrUnicodeEscape(b)
	case modeMLStart:
		return p.stepMLStart(b)
	case modeMLStartCR:
		return p.stepMLStartCR(b)
	case modeMLBasic:
		return p.stepMLBasic(b)
	case modeMLLiteral:
		return p.stepMLLiteral(b)
	case modeMLQuote:
		return p.stepMLQuote(b)
	case modeMLCR:
		return p.stepMLCR(b)
	case modeEscTrimCheck:
		return p.stepEscTrimCheck(b)
	case modeEscCR:
		return p.stepEscCR(b)
	case modeEscTrim:
		return p.stepEscTrim(b)
	case modeArrayStart:
		return p.stepArrayStart(b)
	case modeArrayAfterValue:
		return p.stepArrayAfterValue(b)
	case modeArrayAfterComma:
		return p.stepArrayAfterComma(b)
	case modeArrayStartCR:
		return p.stepArrayStartCR(b)
	case modeArrayAfterCR:
		return p.stepArrayAfterCR(b)
	case modeArrayCommaCR:
		return p.stepArrayCommaCR(b)
	case modeInlineStart:
		return p.stepInlineStart(b)
	case modeInlineAfterValue:
		return p.stepInlineAfterValue(b)
	case modeInlineAfterComma:
		return p.stepInlineAfterComma(b)
	default:
		return false, &ParseError{Position: p.pos(), Message: "internal parser state"}
	}
}

const (
	modeTopStart uint8 = iota + 1
	modeTopSpace
	modeTopCR
	modeComment
	modeCommentCR
	modeHeaderOpen
	modeHeaderKeyStart
	modeHeaderArrayClose
	modeKeyStart
	modeBareKey
	modeKeyAfter
	modeKeyBasic
	modeKeyLiteral
	modeValueStart
	modeToken
	modeTokenDateSpace
	modeStrOpenDouble
	modeStrThirdDouble
	modeStrOpenSingle
	modeStrThirdSingle
	modeStrBasic
	modeStrLiteral
	modeStrBasicEscape
	modeStrUnicodeEscape
	modeMLStart
	modeMLStartCR
	modeMLBasic
	modeMLLiteral
	modeMLQuote
	modeMLCR
	modeEscTrimCheck
	modeEscCR
	modeEscTrim
	modeArrayStart
	modeArrayAfterValue
	modeArrayAfterComma
	modeArrayStartCR
	modeArrayAfterCR
	modeArrayCommaCR
	modeInlineStart
	modeInlineAfterValue
	modeInlineAfterComma
)

const (
	keyTop uint8 = iota + 1
	keyHeader
	keyInline
)

// ParseBytes parses a complete document and returns its event stream.
func ParseBytes(src []byte) ([]Event, error) {
	p := NewParser()
	ev, err := p.Feed(src)
	if err != nil {
		return ev, err
	}
	more, err := p.Close()
	if len(more) != 0 {
		ev = append(ev, more...)
	}
	return ev, err
}

// ParseReader consumes r without loading it all into memory and calls h for
// every completed event.
func ParseReader(r io.Reader, h Handler) error {
	if h == nil {
		return errors.New("toml: nil event handler")
	}
	p := NewParser()
	p.SetHandler(h)
	buf := make([]byte, 64*1024)
	for {
		n, err := r.Read(buf)
		if n > 0 {
			if _, ferr := p.Feed(buf[:n]); ferr != nil {
				return ferr
			}
		}
		if err == io.EOF {
			break
		}
		if err != nil {
			return err
		}
	}
	if _, err := p.Close(); err != nil {
		return err
	}
	return nil
}

// DecodeBytes parses src and builds a normalized document.
func DecodeBytes(src []byte) (map[string]any, error) {
	events, err := ParseBytes(src)
	if err != nil {
		return nil, err
	}
	return Build(events)
}

// Build materializes a document from an event stream.
func Build(events []Event) (map[string]any, error) {
	root := make(map[string]any)
	for _, ev := range events {
		switch ev.Kind {
		case EventKeyValue:
			if err := insertEventValue(root, ev); err != nil {
				return nil, err
			}
		case EventTable:
			if _, err := eventTable(root, ev); err != nil {
				return nil, err
			}
		case EventArrayTable:
			if _, err := eventArrayTable(root, ev); err != nil {
				return nil, err
			}
		}
	}
	return root, nil
}

func eventTable(root map[string]any, ev Event) (map[string]any, error) {
	cur := root
	for i, key := range ev.Path {
		idx := -1
		if i < len(ev.ArrayIndexes) {
			idx = ev.ArrayIndexes[i]
		}
		if idx >= 0 {
			arr, ok := cur[key].([]map[string]any)
			if !ok {
				arr = make([]map[string]any, idx+1)
				cur[key] = arr
			}
			for len(arr) <= idx {
				arr = append(arr, make(map[string]any))
			}
			cur[key] = arr
			cur = arr[idx]
			continue
		}
		if next, ok := cur[key].(map[string]any); ok {
			cur = next
			continue
		}
		if i == len(ev.Path)-1 {
			next := make(map[string]any)
			cur[key] = next
			cur = next
			break
		}
		next := make(map[string]any)
		cur[key] = next
		cur = next
	}
	return cur, nil
}

func eventArrayTable(root map[string]any, ev Event) (map[string]any, error) {
	cur := root
	for i, key := range ev.Path {
		idx := -1
		if i < len(ev.ArrayIndexes) {
			idx = ev.ArrayIndexes[i]
		}
		if idx >= 0 {
			arr, ok := cur[key].([]map[string]any)
			if !ok {
				next := make([]map[string]any, idx+1)
				cur[key] = next
				arr = next
			}
			for len(arr) <= idx {
				arr = append(arr, make(map[string]any))
			}
			if idx == len(arr)-1 && i == len(ev.Path)-1 {
				if arr[idx] == nil {
					arr[idx] = make(map[string]any)
				}
			}
			cur[key] = arr
			cur = arr[idx]
			continue
		}
		next, ok := cur[key].(map[string]any)
		if !ok {
			next = make(map[string]any)
			cur[key] = next
		}
		cur = next
	}
	return cur, nil
}

func insertEventValue(root map[string]any, ev Event) error {
	if len(ev.Path) == 0 {
		return errors.New("toml: key-value event has empty path")
	}
	cur := root
	for i, key := range ev.Path {
		idx := -1
		if i < len(ev.ArrayIndexes) {
			idx = ev.ArrayIndexes[i]
		}
		if i == len(ev.Path)-1 {
			cur[key] = ev.Value.Interface()
			return nil
		}
		if idx >= 0 {
			arr, ok := cur[key].([]map[string]any)
			if !ok {
				return &ParseError{Position: ev.Position, Message: "invalid array-of-tables path"}
			}
			if idx < 0 || idx >= len(arr) {
				return &ParseError{Position: ev.Position, Message: "invalid array-of-tables index"}
			}
			cur = arr[idx]
			continue
		}
		next, ok := cur[key].(map[string]any)
		if !ok {
			next = make(map[string]any)
			cur[key] = next
		}
		cur = next
	}
	return nil
}
