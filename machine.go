package jsonstream

import (
	"encoding/json"
	"errors"
	"strconv"
	"unicode/utf8"
)

type parserState uint8

const (
	stRoot parserState = iota
	stObjectFirst
	stObjectNext
	stObjectColon
	stObjectValue
	stObjectAfter
	stArrayFirst
	stArrayNext
	stArrayAfter
	stString
	stNumber
	stLiteral
	stDone
)

type frame struct {
	Kind      byte
	PathLen   int
	PathDepth int
	Index     int
}

type stringPurpose uint8

const (
	stringValue stringPurpose = iota
	stringKey
)

type stringPhase uint8

const (
	phText stringPhase = iota
	phEscape
	phUnicode
	phNeedLowSurrogate
	phLowEscape
	phLowUnicode
)

// stringDecoder contains only bounded pending sequence state. It never buffers
// the complete string value.
type stringDecoder struct {
	purpose stringPurpose
	phase   stringPhase

	utfWant   int
	utfHave   int
	utfStart  int64
	utfLine   int
	utfColumn int
	utfBuf    [4]byte

	out [4]byte

	escapeStart  int64
	escapeLine   int
	escapeColumn int

	hexCount      int
	hexValue      uint32
	highSurrogate uint16
}

type numberPhase uint8

const (
	numStart numberPhase = iota
	numAfterMinus
	numZero
	numInt
	numDotExpect
	numFrac
	numExpSign
	numExpDigitExpect
	numExpDigits
)

type literalKind uint8

const (
	literalNone literalKind = iota
	literalTrue
	literalFalse
	literalNull
)

func literalKeyword(kind literalKind) string {
	switch kind {
	case literalTrue:
		return "true"
	case literalFalse:
		return "false"
	case literalNull:
		return "null"
	default:
		return ""
	}
}

func numberPhaseComplete(phase numberPhase) bool {
	switch phase {
	case numZero, numInt, numFrac, numExpDigits:
		return true
	default:
		return false
	}
}

func (e *Extractor) step(b byte, offset int64, line, column int) error {
	switch e.state {
	case stRoot:
		if isJSONSpace(b) {
			return nil
		}
		return e.startValue(b, offset, line, column)

	case stDone:
		if isJSONSpace(b) {
			return nil
		}
		return e.fail(offset, line, column, "trailing data after completed JSON value")

	case stObjectFirst, stObjectNext:
		if isJSONSpace(b) {
			return nil
		}
		if b == '"' {
			e.beginKey()
			return nil
		}
		if b == '}' {
			if e.state == stObjectNext {
				return e.fail(offset, line, column, "trailing comma before object closing '}'")
			}
			return e.closeContainer()
		}
		return e.fail(offset, line, column, "expected object key string or '}'")

	case stObjectColon:
		if isJSONSpace(b) {
			return nil
		}
		if b == ':' {
			e.state = stObjectValue
			return nil
		}
		return e.fail(offset, line, column, "expected ':' after object key")

	case stObjectValue:
		if isJSONSpace(b) {
			return nil
		}
		return e.startValue(b, offset, line, column)

	case stObjectAfter:
		if isJSONSpace(b) {
			return nil
		}
		switch b {
		case ',':
			e.state = stObjectNext
			return nil
		case '}':
			return e.closeContainer()
		default:
			return e.fail(offset, line, column, "expected ',' or '}' after object value")
		}

	case stArrayFirst:
		if isJSONSpace(b) {
			return nil
		}
		if b == ']' {
			return e.closeContainer()
		}
		return e.beginArrayElement(b, offset, line, column)

	case stArrayNext:
		if isJSONSpace(b) {
			return nil
		}
		if b == ']' {
			return e.fail(offset, line, column, "trailing comma before array closing ']'")
		}
		return e.beginArrayElement(b, offset, line, column)

	case stArrayAfter:
		if isJSONSpace(b) {
			return nil
		}
		switch b {
		case ',':
			e.state = stArrayNext
			return nil
		case ']':
			return e.closeContainer()
		default:
			return e.fail(offset, line, column, "expected ',' or ']' after array element")
		}

	case stString:
		return e.stepString(b, offset, line, column)

	case stNumber:
		return e.stepNumber(b, offset, line, column)

	case stLiteral:
		return e.stepLiteral(b, offset, line, column)
	}

	return nil
}

func (e *Extractor) startValue(b byte, offset int64, line, column int) error {
	switch {
	case b == '{':
		e.pushContainer('o')
		return nil
	case b == '[':
		e.pushContainer('a')
		return nil
	case b == '"':
		e.beginStringValue()
		return nil
	case b == '-' || (b >= '0' && b <= '9'):
		e.beginNumber(b)
		return nil
	case b == 't':
		e.beginLiteral(literalTrue, b)
		return nil
	case b == 'f':
		e.beginLiteral(literalFalse, b)
		return nil
	case b == 'n':
		e.beginLiteral(literalNull, b)
		return nil
	default:
		return e.fail(offset, line, column, "invalid JSON value")
	}
}

func (e *Extractor) pushContainer(kind byte) {
	e.stack = append(e.stack, frame{
		Kind:      kind,
		PathLen:   len(e.pathBuffer),
		PathDepth: len(e.path),
	})
	if kind == 'o' {
		e.state = stObjectFirst
	} else {
		e.state = stArrayFirst
	}
}

func (e *Extractor) beginArrayElement(b byte, offset int64, line, column int) error {
	parent := &e.stack[len(e.stack)-1]
	segment := PathSegment{
		Object: false,
		Start:  len(e.pathBuffer),
		Index:  parent.Index,
	}
	e.pathBuffer = append(e.pathBuffer, '[')
	e.pathBuffer = strconv.AppendInt(e.pathBuffer, int64(parent.Index), 10)
	e.pathBuffer = append(e.pathBuffer, ']')
	e.path = append(e.path, segment)
	parent.Index++
	return e.startValue(b, offset, line, column)
}

func (e *Extractor) closeContainer() error {
	if len(e.stack) == 0 {
		return e.fail(e.offset, e.line, e.column, "internal parser error: container stack is empty")
	}
	closed := e.stack[len(e.stack)-1]
	e.stack = e.stack[:len(e.stack)-1]
	e.pathBuffer = e.pathBuffer[:closed.PathLen]
	e.path = e.path[:closed.PathDepth]
	e.popLastPathSegment()

	if len(e.stack) == 0 {
		e.state = stDone
		return nil
	}
	if e.stack[len(e.stack)-1].Kind == 'o' {
		e.state = stObjectAfter
	} else {
		e.state = stArrayAfter
	}
	return nil
}

func (e *Extractor) finishValue() {
	e.popLastPathSegment()
	if len(e.stack) == 0 {
		e.state = stDone
		return
	}
	if e.stack[len(e.stack)-1].Kind == 'o' {
		e.state = stObjectAfter
	} else {
		e.state = stArrayAfter
	}
}

func (e *Extractor) popLastPathSegment() {
	if len(e.path) == 0 {
		return
	}
	last := e.path[len(e.path)-1]
	e.pathBuffer = e.pathBuffer[:last.Start]
	e.path = e.path[:len(e.path)-1]
}

func (e *Extractor) beginKey() {
	e.str = stringDecoder{}
	e.str.purpose = stringKey
	e.keySeg = PathSegment{Object: true, Start: len(e.pathBuffer)}
	e.pathBuffer = append(e.pathBuffer, '.')
	e.keySeg.KeyStart = len(e.pathBuffer)
	e.state = stString
}

func (e *Extractor) beginStringValue() {
	e.str = stringDecoder{purpose: stringValue}
	e.active = e.selectStringRoutes()
	e.state = stString
}

func (e *Extractor) selectStringRoutes() []*route {
	e.active = e.active[:0]
	for _, candidate := range e.routes {
		if candidate.kind == routeString && candidate.path.Matches(e.path, e.pathBuffer) {
			e.active = append(e.active, candidate)
		}
	}
	return e.active
}

func (e *Extractor) endString() error {
	if e.str.purpose == stringKey {
		e.keySeg.KeyLen = len(e.pathBuffer) - e.keySeg.KeyStart
		e.path = append(e.path, e.keySeg)
		e.str = stringDecoder{}
		e.state = stObjectColon
		return nil
	}

	e.active = e.active[:0]
	e.str = stringDecoder{}
	e.finishValue()
	return nil
}

func (e *Extractor) emitDecoded(chunk []byte) {
	if e.str.purpose == stringKey {
		e.pathBuffer = append(e.pathBuffer, chunk...)
		return
	}
	for _, candidate := range e.active {
		candidate.onString(e.pathBuffer, chunk)
	}
}

func (e *Extractor) stepString(b byte, offset int64, line, column int) error {
	decoder := &e.str

	switch decoder.phase {
	case phText:
		if decoder.utfHave != 0 {
			return e.feedRawContinuation(b, offset, line, column)
		}
		if b == '"' {
			return e.endString()
		}
		if b == '\\' {
			decoder.phase = phEscape
			decoder.escapeStart = offset
			decoder.escapeLine = line
			decoder.escapeColumn = column
			return nil
		}
		if b < 0x20 {
			return e.fail(offset, line, column, "unescaped control character U+%04X", b)
		}
		return e.feedRawLeadOrASCII(b, offset, line, column)

	case phEscape:
		return e.stepSimpleEscape(b, offset, line, column)

	case phUnicode:
		return e.stepUnicodeHex(b, offset, line, column, false)

	case phNeedLowSurrogate:
		if b != '\\' {
			return e.fail(offset, line, column,
				"high surrogate escape must be immediately followed by a low surrogate \\u escape")
		}
		decoder.phase = phLowEscape
		decoder.escapeStart = offset
		decoder.escapeLine = line
		decoder.escapeColumn = column
		return nil

	case phLowEscape:
		if b != 'u' {
			return e.fail(offset, line, column, "expected 'u' after low surrogate escape backslash")
		}
		decoder.phase = phLowUnicode
		decoder.hexCount = 0
		decoder.hexValue = 0
		return nil

	case phLowUnicode:
		return e.stepUnicodeHex(b, offset, line, column, true)
	}

	return nil
}

func (e *Extractor) stepSimpleEscape(b byte, offset int64, line, column int) error {
	decoder := &e.str
	var decoded byte
	switch b {
	case '"':
		decoded = '"'
	case '\\':
		decoded = '\\'
	case '/':
		decoded = '/'
	case 'b':
		decoded = '\b'
	case 'f':
		decoded = '\f'
	case 'n':
		decoded = '\n'
	case 'r':
		decoded = '\r'
	case 't':
		decoded = '\t'
	case 'u':
		decoder.phase = phUnicode
		decoder.hexCount = 0
		decoder.hexValue = 0
		return nil
	default:
		return e.fail(offset, line, column, "invalid string escape '\\%c' (0x%02X)", printableEscape(b), b)
	}

	decoder.out[0] = decoded
	e.emitDecoded(decoder.out[:1])
	decoder.phase = phText
	return nil
}

func printableEscape(b byte) rune {
	if b >= 0x20 && b < 0x7F {
		return rune(b)
	}
	return '?'
}

func (e *Extractor) feedRawLeadOrASCII(b byte, offset int64, line, column int) error {
	decoder := &e.str
	if b < 0x80 {
		decoder.out[0] = b
		e.emitDecoded(decoder.out[:1])
		return nil
	}

	var want int
	switch {
	case b >= 0xC2 && b <= 0xDF:
		want = 2
	case b >= 0xE0 && b <= 0xEF:
		want = 3
	case b >= 0xF0 && b <= 0xF4:
		want = 4
	default:
		return e.fail(offset, line, column, "invalid UTF-8 lead byte 0x%02X", b)
	}

	decoder.utfBuf[0] = b
	decoder.utfWant = want
	decoder.utfHave = 1
	decoder.utfStart = offset
	decoder.utfLine = line
	decoder.utfColumn = column
	return nil
}

func (e *Extractor) feedRawContinuation(b byte, offset int64, line, column int) error {
	decoder := &e.str
	if b&0xC0 != 0x80 {
		return e.fail(offset, line, column, "invalid UTF-8 continuation byte 0x%02X", b)
	}

	decoder.utfBuf[decoder.utfHave] = b
	decoder.utfHave++
	if decoder.utfHave < decoder.utfWant {
		return nil
	}

	chunk := decoder.utfBuf[:decoder.utfWant]
	if !utf8.Valid(chunk) {
		return e.fail(decoder.utfStart, decoder.utfLine, decoder.utfColumn,
			"invalid UTF-8 encoded rune at sequence start")
	}
	e.emitDecoded(chunk)
	decoder.utfWant = 0
	decoder.utfHave = 0
	return nil
}

func (e *Extractor) stepUnicodeHex(b byte, offset int64, line, column int, lowSurrogate bool) error {
	decoder := &e.str
	digit, ok := hexDigitValue(b)
	if !ok {
		return e.fail(offset, line, column, "invalid Unicode escape hex digit 0x%02X", b)
	}

	decoder.hexValue = decoder.hexValue<<4 | digit
	decoder.hexCount++
	if decoder.hexCount < 4 {
		return nil
	}

	codeUnit := rune(decoder.hexValue)
	if lowSurrogate {
		if !isLowSurrogate(codeUnit) {
			return e.fail(decoder.escapeStart, decoder.escapeLine, decoder.escapeColumn,
				"expected low surrogate U+DC00..U+DFFF but found U+%04X", codeUnit)
		}
		r := combineSurrogates(decoder.highSurrogate, uint16(codeUnit))
		n := utf8.EncodeRune(decoder.out[:], r)
		e.emitDecoded(decoder.out[:n])
		decoder.phase = phText
		return nil
	}

	if isHighSurrogate(codeUnit) {
		decoder.highSurrogate = uint16(codeUnit)
		decoder.phase = phNeedLowSurrogate
		return nil
	}
	if isLowSurrogate(codeUnit) {
		return e.fail(decoder.escapeStart, decoder.escapeLine, decoder.escapeColumn,
			"unpaired low surrogate U+%04X", codeUnit)
	}

	n := utf8.EncodeRune(decoder.out[:], codeUnit)
	e.emitDecoded(decoder.out[:n])
	decoder.phase = phText
	return nil
}

func (e *Extractor) closeStringAtEOF() error {
	decoder := &e.str
	switch decoder.phase {
	case phNeedLowSurrogate:
		return e.fail(decoder.escapeStart, decoder.escapeLine, decoder.escapeColumn,
			"unpaired high surrogate escape; expected a matching low surrogate")
	case phText:
		if decoder.utfHave != 0 {
			return e.fail(decoder.utfStart, decoder.utfLine, decoder.utfColumn,
				"truncated UTF-8 sequence at end of input")
		}
		return e.fail(e.offset, e.line, e.column, "unterminated string")
	default:
		return e.fail(e.offset, e.line, e.column, "truncated string escape at end of input")
	}
}

func (e *Extractor) beginNumber(b byte) {
	e.number = e.number[:0]
	e.number = append(e.number, b)
	switch b {
	case '-':
		e.numPhase = numAfterMinus
	case '0':
		e.numPhase = numZero
	default:
		e.numPhase = numInt
	}
	e.state = stNumber
}

func isNumberDelimiter(b byte) bool {
	return isJSONSpace(b) || b == ',' || b == '}' || b == ']'
}

func (e *Extractor) stepNumber(b byte, offset int64, line, column int) error {
	if isNumberDelimiter(b) {
		if !numberPhaseComplete(e.numPhase) {
			return e.fail(offset, line, column, "incomplete numeric literal")
		}
		if err := e.completeNumber(); err != nil {
			return err
		}
		return e.step(b, offset, line, column)
	}
	if err := e.acceptNumberByte(b, offset, line, column); err != nil {
		return err
	}
	e.number = append(e.number, b)
	return nil
}

func (e *Extractor) acceptNumberByte(b byte, offset int64, line, column int) error {
	digit := b >= '0' && b <= '9'
	switch e.numPhase {
	case numAfterMinus:
		switch {
		case b == '0':
			e.numPhase = numZero
		case b >= '1' && b <= '9':
			e.numPhase = numInt
		default:
			return e.fail(offset, line, column, "expected digit after '-' in number")
		}

	case numZero:
		switch {
		case b == '.':
			e.numPhase = numDotExpect
		case b == 'e' || b == 'E':
			e.numPhase = numExpSign
		default:
			return e.fail(offset, line, column, "invalid number after leading zero")
		}

	case numInt:
		switch {
		case digit:
		case b == '.':
			e.numPhase = numDotExpect
		case b == 'e' || b == 'E':
			e.numPhase = numExpSign
		default:
			return e.fail(offset, line, column, "invalid byte in number")
		}

	case numDotExpect:
		if !digit {
			return e.fail(offset, line, column, "expected digit after decimal point")
		}
		e.numPhase = numFrac

	case numFrac:
		switch {
		case digit:
		case b == 'e' || b == 'E':
			e.numPhase = numExpSign
		default:
			return e.fail(offset, line, column, "invalid byte in fractional number")
		}

	case numExpSign:
		switch {
		case b == '+' || b == '-':
			e.numPhase = numExpDigitExpect
		case digit:
			e.numPhase = numExpDigits
		default:
			return e.fail(offset, line, column, "expected exponent sign or digit")
		}

	case numExpDigitExpect:
		if !digit {
			return e.fail(offset, line, column, "expected exponent digit")
		}
		e.numPhase = numExpDigits

	case numExpDigits:
		if !digit {
			return e.fail(offset, line, column, "invalid byte in exponent")
		}
	}
	return nil
}

func (e *Extractor) completeNumber() error {
	raw := string(e.number)
	value, err := strconv.ParseFloat(raw, 64)
	if err != nil {
		if errors.Is(err, strconv.ErrRange) {
			e.emitScalar(json.Number(raw))
		} else {
			return e.fail(e.offset, e.line, e.column, "invalid numeric literal %q", raw)
		}
	} else {
		e.emitScalar(value)
	}

	e.number = e.number[:0]
	e.numPhase = numStart
	e.finishValue()
	return nil
}

func (e *Extractor) beginLiteral(kind literalKind, first byte) {
	e.literalKind = kind
	e.literalN = 1
	e.literal[0] = first
	e.state = stLiteral
}

func (e *Extractor) stepLiteral(b byte, offset int64, line, column int) error {
	keyword := literalKeyword(e.literalKind)
	if e.literalN >= len(keyword) {
		return e.fail(offset, line, column, "internal parser error: literal already complete")
	}
	expected := keyword[e.literalN]
	if b != expected {
		return e.fail(offset, line, column, "invalid JSON literal; expected %q", keyword)
	}

	e.literal[e.literalN] = b
	e.literalN++
	if e.literalN < len(keyword) {
		return nil
	}

	var value any
	switch e.literalKind {
	case literalTrue:
		value = true
	case literalFalse:
		value = false
	case literalNull:
		value = nil
	}
	e.emitScalar(value)
	e.literalKind = literalNone
	e.literalN = 0
	e.finishValue()
	return nil
}

func (e *Extractor) emitScalar(value any) {
	for _, candidate := range e.routes {
		if candidate.kind != routeScalar {
			continue
		}
		if candidate.path.Matches(e.path, e.pathBuffer) {
			candidate.onScalar(e.pathBuffer, value)
		}
	}
}
