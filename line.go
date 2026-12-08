package openmetrics

import (
	"errors"
	"strconv"
	"unicode/utf8"
)

type lineParser struct {
	line   []byte
	pos    int
	base   int64
	lineNo int64
}

func parseLine(line []byte, base int64, lineNumber int64) (*Metadata, *Sample, *LineError) {
	parser := &lineParser{line: line, base: base, lineNo: lineNumber}
	parser.skipHorizontalSpaces()
	if parser.atEnd() {
		return nil, nil, nil
	}
	if parser.peek() == '#' {
		return parser.parseComment()
	}
	return parser.parseSample()
}

func (p *lineParser) atEnd() bool {
	return p.pos >= len(p.line)
}

func (p *lineParser) peek() byte {
	if p.atEnd() {
		return 0
	}
	return p.line[p.pos]
}

func (p *lineParser) skipHorizontalSpaces() int {
	start := p.pos
	for !p.atEnd() && isHorizontalSpace(p.line[p.pos]) {
		p.pos++
	}
	return p.pos - start
}

func isHorizontalSpace(b byte) bool {
	return b == ' ' || b == '\t'
}

func isMetricNameStart(b byte) bool {
	return b == '_' || b == ':' || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z')
}

func isMetricNamePart(b byte) bool {
	return isMetricNameStart(b) || (b >= '0' && b <= '9')
}

func isLabelNameStart(b byte) bool {
	return b == '_' || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z')
}

func isLabelNamePart(b byte) bool {
	return isLabelNameStart(b) || (b >= '0' && b <= '9')
}

func (p *lineParser) errorf(kind ErrorKind, sentinel error, local int, format string, args ...any) *LineError {
	lineError := makeLineError(kind, sentinel, p.lineNo, p.base, p.base+int64(len(p.line)), local, format, args...)
	return &lineError
}

func (p *lineParser) parseComment() (*Metadata, *Sample, *LineError) {
	hashPosition := p.pos
	p.pos++
	p.skipHorizontalSpaces()
	keywordStart := p.pos
	keyword := p.readToken()
	if len(keyword) == 0 {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, hashPosition, "missing directive keyword after '#'")
	}

	switch string(keyword) {
	case "TYPE":
		return p.parseTypeDirective(keywordStart)
	case "HELP":
		return p.parseHelpDirective(keywordStart)
	case "UNIT":
		return p.parseUnitDirective(keywordStart)
	case "EOF":
		return p.parseEOFDirective(keywordStart)
	default:
		return nil, nil, nil
	}
}

func (p *lineParser) readToken() []byte {
	start := p.pos
	for !p.atEnd() && !isHorizontalSpace(p.line[p.pos]) {
		p.pos++
	}
	return p.line[start:p.pos]
}

func (p *lineParser) readMetricName() ([]byte, *LineError) {
	start := p.pos
	if p.atEnd() || !isMetricNameStart(p.peek()) {
		return nil, p.errorf(ErrorInvalidMetricName, ErrInvalidMetricName, p.pos, "expected metric name")
	}
	p.pos++
	for !p.atEnd() {
		b := p.peek()
		if isHorizontalSpace(b) || b == '{' {
			break
		}
		if !isMetricNamePart(b) {
			return nil, p.errorf(ErrorInvalidMetricName, ErrInvalidMetricName, p.pos, "invalid byte %q in metric name", b)
		}
		p.pos++
	}
	return p.line[start:p.pos], nil
}

func (p *lineParser) parseTypeDirective(keywordStart int) (*Metadata, *Sample, *LineError) {
	p.skipHorizontalSpaces()
	family, lineError := p.readMetricName()
	if lineError != nil {
		return nil, nil, lineError
	}
	p.skipHorizontalSpaces()
	typeStart := p.pos
	typeName := p.readToken()
	if len(typeName) == 0 {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, typeStart, "missing TYPE name")
	}
	if !isTypeToken(typeName) {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, typeStart, "invalid metric type %q", typeName)
	}
	p.skipHorizontalSpaces()
	if !p.atEnd() {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, p.pos, "unexpected trailing text after TYPE declaration")
	}

	metadata := &Metadata{
		Kind:        MetadataType,
		Family:      string(family),
		Type:        string(typeName),
		LineNumber:  p.lineNo,
		StartOffset: p.base,
		Offset:      p.base + int64(keywordStart),
	}
	return metadata, nil, nil
}

func isTypeToken(token []byte) bool {
	if len(token) == 0 || !isLabelNameStart(token[0]) {
		return false
	}
	for _, b := range token[1:] {
		if !isLabelNamePart(b) {
			return false
		}
	}
	return true
}

func (p *lineParser) parseHelpDirective(keywordStart int) (*Metadata, *Sample, *LineError) {
	p.skipHorizontalSpaces()
	family, lineError := p.readMetricName()
	if lineError != nil {
		return nil, nil, lineError
	}
	if !p.atEnd() && !isHorizontalSpace(p.line[p.pos]) {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, p.pos, "expected whitespace after HELP family name")
	}
	p.skipHorizontalSpaces()
	text, helpError := p.parseHelpText()
	if helpError != nil {
		return nil, nil, helpError
	}
	p.pos = len(p.line)
	metadata := &Metadata{
		Kind:        MetadataHelp,
		Family:      string(family),
		Text:        text,
		LineNumber:  p.lineNo,
		StartOffset: p.base,
		Offset:      p.base + int64(keywordStart),
	}
	return metadata, nil, nil
}

func (p *lineParser) parseUnitDirective(keywordStart int) (*Metadata, *Sample, *LineError) {
	p.skipHorizontalSpaces()
	family, lineError := p.readMetricName()
	if lineError != nil {
		return nil, nil, lineError
	}
	if !p.atEnd() && !isHorizontalSpace(p.line[p.pos]) {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, p.pos, "expected whitespace after UNIT family name")
	}
	p.skipHorizontalSpaces()
	unitStart := p.pos
	unitToken := p.readToken()
	if len(unitToken) == 0 {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, unitStart, "missing UNIT value")
	}
	p.skipHorizontalSpaces()
	if !p.atEnd() {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, p.pos, "unexpected trailing text after UNIT value")
	}
	if !utf8.Valid(unitToken) {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, unitStart, "UNIT value must be valid UTF-8")
	}
	metadata := &Metadata{
		Kind:        MetadataUnit,
		Family:      string(family),
		Text:        string(unitToken),
		LineNumber:  p.lineNo,
		StartOffset: p.base,
		Offset:      p.base + int64(keywordStart),
	}
	return metadata, nil, nil
}

func (p *lineParser) parseHelpText() (string, *LineError) {
	start := p.pos
	end := len(p.line)
	for end > start && isHorizontalSpace(p.line[end-1]) {
		end--
	}

	decoded := make([]byte, 0, end-start)
	for pos := start; pos < end; {
		b := p.line[pos]
		if b == '\\' {
			escapeStart := pos
			pos++
			if pos >= end {
				return "", p.errorf(ErrorInvalidDirective, ErrInvalidDirective, escapeStart, "unterminated HELP escape")
			}
			switch p.line[pos] {
			case '\\':
				decoded = append(decoded, '\\')
				pos++
			case 'n':
				decoded = append(decoded, '\n')
				pos++
			default:
				return "", p.errorf(ErrorInvalidDirective, ErrInvalidDirective, escapeStart, "unsupported HELP escape \\%c", p.line[pos])
			}
			continue
		}
		decoded = append(decoded, b)
		pos++
	}

	if !utf8.Valid(decoded) {
		return "", p.errorf(ErrorInvalidDirective, ErrInvalidDirective, start, "HELP text must be valid UTF-8")
	}
	return string(decoded), nil
}

func (p *lineParser) parseEOFDirective(keywordStart int) (*Metadata, *Sample, *LineError) {
	p.skipHorizontalSpaces()
	if !p.atEnd() {
		return nil, nil, p.errorf(ErrorInvalidDirective, ErrInvalidDirective, p.pos, "unexpected text after EOF marker")
	}
	metadata := &Metadata{
		Kind:        MetadataEOF,
		LineNumber:  p.lineNo,
		StartOffset: p.base,
		Offset:      p.base + int64(keywordStart),
	}
	return metadata, nil, nil
}

func (p *lineParser) parseSample() (*Metadata, *Sample, *LineError) {
	nameStart := p.pos
	name, lineError := p.readMetricName()
	if lineError != nil {
		return nil, nil, lineError
	}

	sample := &Sample{
		Name:        string(name),
		LineNumber:  p.lineNo,
		StartOffset: p.base,
	}

	if p.peek() == '{' {
		labels, labelError := p.parseLabelSet()
		if labelError != nil {
			return nil, nil, labelError
		}
		sample.Labels = labels
	}

	labelSetEnd := p.pos
	spaces := p.skipHorizontalSpaces()
	if labelSetEnd > nameStart && spaces == 0 && !p.atEnd() {
		return nil, nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, p.pos, "expected whitespace before sample value")
	}
	if p.atEnd() {
		return nil, nil, p.errorf(ErrorInvalidNumber, ErrInvalidNumber, p.pos, "missing sample value")
	}

	value, next, numberError := p.parseNumberAt(p.pos, ErrorInvalidNumber, ErrInvalidNumber, "sample value")
	if numberError != nil {
		return nil, nil, numberError
	}
	sample.Value = value
	p.pos = next

	spaces = p.skipHorizontalSpaces()
	if p.peek() == '#' {
		if spaces == 0 {
			return nil, nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, p.pos, "expected whitespace before exemplar")
		}
		exemplar, exemplarError := p.parseExemplar()
		if exemplarError != nil {
			return nil, nil, exemplarError
		}
		sample.Exemplar = exemplar
		return nil, sample, nil
	}

	if !p.atEnd() {
		timestamp, nextTimestamp, timestampError := p.parseNumberAt(p.pos, ErrorInvalidTimestamp, ErrInvalidTimestamp, "timestamp")
		if timestampError != nil {
			return nil, nil, timestampError
		}
		sample.HasTimestamp = true
		sample.Timestamp = timestamp
		p.pos = nextTimestamp
		timestampSpaces := p.skipHorizontalSpaces()
		if p.peek() == '#' && timestampSpaces == 0 {
			return nil, nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, p.pos, "expected whitespace before exemplar")
		}
	}

	if p.peek() == '#' {
		exemplar, exemplarError := p.parseExemplar()
		if exemplarError != nil {
			return nil, nil, exemplarError
		}
		sample.Exemplar = exemplar
	} else if !p.atEnd() {
		return nil, nil, p.errorf(ErrorInvalidLine, ErrInvalidLine, p.pos, "unexpected trailing data after sample")
	}

	return nil, sample, nil
}

func (p *lineParser) parseLabelSet() ([]Label, *LineError) {
	bracePosition := p.pos
	p.pos++
	p.skipHorizontalSpaces()

	if p.peek() == '}' {
		p.pos++
		return nil, nil
	}

	labels := make([]Label, 0, 4)
	seen := make(map[string]struct{}, 4)
	for {
		p.skipHorizontalSpaces()
		if p.atEnd() {
			return nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, bracePosition, "unterminated label set")
		}
		if p.peek() == '}' {
			p.pos++
			return labels, nil
		}

		nameStart := p.pos
		if !isLabelNameStart(p.peek()) {
			return nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, nameStart, "invalid label key")
		}
		p.pos++
		for !p.atEnd() && isLabelNamePart(p.peek()) {
			p.pos++
		}
		name := string(p.line[nameStart:p.pos])
		if _, exists := seen[name]; exists {
			return nil, p.errorf(ErrorDuplicateLabel, ErrDuplicateLabelKey, nameStart, "duplicate label key %q", name)
		}
		seen[name] = struct{}{}

		p.skipHorizontalSpaces()
		if p.peek() != '=' {
			return nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, p.pos, "expected '=' after label key %q", name)
		}
		p.pos++
		p.skipHorizontalSpaces()
		if p.peek() != '"' {
			return nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, p.pos, "expected quoted value for label %q", name)
		}

		value, next, valueError := p.parseQuotedLabelValue(p.pos)
		if valueError != nil {
			return nil, valueError
		}
		labels = append(labels, Label{Name: name, Value: value})
		p.pos = next

		p.skipHorizontalSpaces()
		if p.atEnd() {
			return nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, p.pos, "unterminated label set")
		}
		switch p.peek() {
		case ',':
			p.pos++
			p.skipHorizontalSpaces()
		case '}':
			p.pos++
			return labels, nil
		default:
			return nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, p.pos, "expected ',' or '}' after label %q", name)
		}
	}
}

func (p *lineParser) parseQuotedLabelValue(start int) (string, int, *LineError) {
	if p.line[start] != '"' {
		return "", start, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, start, "expected opening quote")
	}

	value := make([]byte, 0, len(p.line)-start)
	pos := start + 1
	for pos < len(p.line) {
		b := p.line[pos]
		if b == '"' {
			if !utf8.Valid(value) {
				return "", pos, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, start, "label value is not valid UTF-8")
			}
			return string(value), pos + 1, nil
		}
		if b == '\\' {
			escapeStart := pos
			pos++
			if pos >= len(p.line) {
				return "", pos, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, escapeStart, "unterminated label escape")
			}
			escaped := p.line[pos]
			switch escaped {
			case '\\':
				value = append(value, '\\')
				pos++
			case '"':
				value = append(value, '"')
				pos++
			case 'n':
				value = append(value, '\n')
				pos++
			case 'r':
				value = append(value, '\r')
				pos++
			case 't':
				value = append(value, '\t')
				pos++
			case 'a':
				value = append(value, '\a')
				pos++
			case 'b':
				value = append(value, '\b')
				pos++
			case 'f':
				value = append(value, '\f')
				pos++
			case 'v':
				value = append(value, '\v')
				pos++
			case 'x':
				decoded, next, ok := parseHexEscape(p.line, pos+1, 2)
				if !ok {
					return "", pos, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, pos-1, "invalid \\xHH label escape")
				}
				value = append(value, decoded)
				pos = next
			case 'u':
				runeValue, next, ok := parseUnicodeEscape(p.line, pos+1, 4)
				if !ok {
					return "", pos, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, pos-1, "invalid \\uXXXX label escape")
				}
				value = utf8.AppendRune(value, runeValue)
				pos = next
			case 'U':
				runeValue, next, ok := parseUnicodeEscape(p.line, pos+1, 8)
				if !ok {
					return "", pos, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, pos-1, "invalid \\UXXXXXXXX label escape")
				}
				value = utf8.AppendRune(value, runeValue)
				pos = next
			default:
				return "", pos, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, escapeStart, "unsupported label escape \\%c", escaped)
			}
			continue
		}
		if b < 0x20 && b != '\t' {
			return "", pos, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, pos, "raw control character in quoted label value")
		}
		value = append(value, b)
		pos++
	}
	return "", pos, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, start, "missing closing quote in label value")
}

func parseHexEscape(line []byte, start, width int) (byte, int, bool) {
	if start+width > len(line) {
		return 0, start, false
	}
	number, err := strconv.ParseUint(string(line[start:start+width]), 16, 8)
	if err != nil {
		return 0, start, false
	}
	return byte(number), start + width, true
}

func parseUnicodeEscape(line []byte, start, width int) (rune, int, bool) {
	if start+width > len(line) {
		return 0, start, false
	}
	number, err := strconv.ParseUint(string(line[start:start+width]), 16, 32)
	if err != nil {
		return 0, start, false
	}
	return rune(number), start + width, true
}

func (p *lineParser) parseExemplar() (*Exemplar, *LineError) {
	hashPosition := p.pos
	p.pos++
	p.skipHorizontalSpaces()
	if p.peek() != '{' {
		return nil, p.errorf(ErrorInvalidLabelSet, ErrInvalidLabelSet, hashPosition, "expected label set after exemplar '#'")
	}
	labels, labelError := p.parseLabelSet()
	if labelError != nil {
		return nil, labelError
	}
	p.skipHorizontalSpaces()
	if p.atEnd() {
		return nil, p.errorf(ErrorInvalidNumber, ErrInvalidNumber, p.pos, "missing exemplar value")
	}
	value, next, numberError := p.parseNumberAt(p.pos, ErrorInvalidNumber, ErrInvalidNumber, "exemplar value")
	if numberError != nil {
		return nil, numberError
	}
	exemplar := &Exemplar{Labels: labels, Value: value}
	p.pos = next
	p.skipHorizontalSpaces()
	if !p.atEnd() && p.peek() != '#' {
		timestamp, nextTimestamp, timestampError := p.parseNumberAt(p.pos, ErrorInvalidTimestamp, ErrInvalidTimestamp, "exemplar timestamp")
		if timestampError != nil {
			return nil, timestampError
		}
		exemplar.HasTimestamp = true
		exemplar.Timestamp = timestamp
		p.pos = nextTimestamp
		p.skipHorizontalSpaces()
	}
	if !p.atEnd() {
		return nil, p.errorf(ErrorInvalidLine, ErrInvalidLine, p.pos, "unexpected trailing data after exemplar")
	}
	return exemplar, nil
}

func (p *lineParser) parseNumberAt(start int, kind ErrorKind, sentinel error, field string) (float64, int, *LineError) {
	token, next, valid := scanNumber(p.line, start)
	if !valid {
		return 0, start, p.errorf(kind, sentinel, start, "invalid %s %q", field, p.line[start:minInt(start+32, len(p.line))])
	}
	value, err := strconv.ParseFloat(string(token), 64)
	if err != nil && !errors.Is(err, strconv.ErrRange) {
		return 0, start, p.errorf(kind, sentinel, start, "invalid %s %q", field, token)
	}
	return value, next, nil
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func scanNumber(line []byte, start int) ([]byte, int, bool) {
	pos := start
	if pos >= len(line) {
		return nil, pos, false
	}

	if line[pos] == 'N' && hasPrefixAt(line, pos, "NaN") {
		end := pos + 3
		if end == len(line) || isNumberBoundary(line[end]) {
			return line[start:end], end, true
		}
		return nil, start, false
	}

	if line[pos] == '+' || line[pos] == '-' {
		pos++
		if pos >= len(line) {
			return nil, start, false
		}
	}

	if line[pos] == 'I' && hasPrefixAt(line, pos, "Inf") {
		end := pos + 3
		if end == len(line) || isNumberBoundary(line[end]) {
			return line[start:end], end, true
		}
		return nil, start, false
	}

	digitsBeforeDot := 0
	for pos < len(line) && isDigit(line[pos]) {
		pos++
		digitsBeforeDot++
	}

	digitsAfterDot := 0
	if pos < len(line) && line[pos] == '.' {
		pos++
		for pos < len(line) && isDigit(line[pos]) {
			pos++
			digitsAfterDot++
		}
	}

	if digitsBeforeDot == 0 && digitsAfterDot == 0 {
		return nil, start, false
	}

	if pos < len(line) && (line[pos] == 'e' || line[pos] == 'E') {
		pos++
		if pos < len(line) && (line[pos] == '+' || line[pos] == '-') {
			pos++
		}
		exponentDigits := 0
		for pos < len(line) && isDigit(line[pos]) {
			pos++
			exponentDigits++
		}
		if exponentDigits == 0 {
			return nil, start, false
		}
	}

	if pos < len(line) && !isNumberBoundary(line[pos]) {
		return nil, start, false
	}
	return line[start:pos], pos, true
}

func isDigit(b byte) bool {
	return b >= '0' && b <= '9'
}

func isNumberBoundary(b byte) bool {
	return isHorizontalSpace(b) || b == '#'
}

func hasPrefixAt(line []byte, pos int, prefix string) bool {
	return pos+len(prefix) <= len(line) && string(line[pos:pos+len(prefix)]) == prefix
}
