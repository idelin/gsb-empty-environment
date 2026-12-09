package kdl

import (
	"strconv"
	"strings"
	"unicode"
	"unicode/utf8"
)

// stringScan contains only the currently active string token. Its raw body is
// proportional to that single token and is released when the string completes.
type stringScan struct {
	tokenStart   Position
	bodyBase     Position
	raw          []byte
	hashCount    int
	quoteCount   int
	multi        bool
	rawLiteral   bool
	expectOpenNL bool

	inCandidate   bool
	quoteRun      int
	hashRun       int
	candidateLen  int
	escapePending bool
}

type stringInit struct {
	tokenStart Position
	hashStart  Position
	hashCount  int
	quoteRun   int
	quoteStart Position
	firstEnd   Position
	secondEnd  Position
}

func isLiteralWhitespaceRune(r rune) bool {
	return r == '\t' || r == ' ' || unicode.IsSpace(r)
}

func isKDLNewlineRune(r rune) bool {
	switch r {
	case '\n', '\r', '\v', '\f', 0x85, 0x2028, 0x2029:
		return true
	default:
		return false
	}
}

func isASCIINewlineByte(b byte) bool {
	switch b {
	case '\n', '\r', '\v', '\f':
		return true
	default:
		return false
	}
}

func positionWithinRaw(base Position, raw []byte, index int) Position {
	pos := base
	if index < 0 {
		index = 0
	}
	if index > len(raw) {
		index = len(raw)
	}
	for j := 0; j < index; {
		b := raw[j]
		if b == '\n' {
			pos.Line++
			pos.Column = 1
			pos.RuneColumn = 1
			j++
			continue
		}
		if b == '\r' {
			pos.Column++
			pos.RuneColumn++
			j++
			continue
		}
		if b < 0x80 {
			pos.Column++
			pos.RuneColumn++
			j++
			continue
		}
		r, size := utf8.DecodeRune(raw[j:])
		if size <= 0 {
			size = 1
		}
		if isKDLNewlineRune(r) {
			pos.Line++
			pos.Column = 1
			pos.RuneColumn = 1
		} else {
			pos.Column += size
			pos.RuneColumn++
		}
		j += size
	}
	pos.Offset = base.Offset + index
	return pos
}

// resolveWhitespaceEscapes removes an unescaped backslash plus every
// immediately following literal whitespace rune. Each output byte retains a
// mapping to its original raw body index.
func resolveWhitespaceEscapes(raw []byte) (out []byte, sourceMap []int) {
	for j := 0; j < len(raw); {
		if raw[j] == '\\' && j+1 < len(raw) && raw[j+1] == '\\' {
			out = append(out, '\\', '\\')
			sourceMap = append(sourceMap, j, j+1)
			j += 2
			continue
		}
		if raw[j] == '\\' && j+1 < len(raw) {
			r, size := utf8.DecodeRune(raw[j+1:])
			if isLiteralWhitespaceRune(r) {
				j++
				for j < len(raw) {
					wr, wsize := utf8.DecodeRune(raw[j:])
					if !isLiteralWhitespaceRune(wr) {
						break
					}
					j += wsize
				}
				continue
			}
			_ = size
		}
		out = append(out, raw[j])
		sourceMap = append(sourceMap, j)
		j++
	}
	return out, sourceMap
}

type multiLinePart struct {
	content []byte
	source  []int
}

func splitMultiLineParts(logical []byte, sourceMap []int) []multiLinePart {
	var parts []multiLinePart
	var content []byte
	var sources []int
	flush := func() {
		parts = append(parts, multiLinePart{content: content, source: sources})
		content = nil
		sources = nil
	}
	for j := 0; j < len(logical); {
		newlineSize := 0
		if logical[j] == '\r' && j+1 < len(logical) && logical[j+1] == '\n' {
			newlineSize = 2
		} else if r, size := utf8.DecodeRune(logical[j:]); isKDLNewlineRune(r) {
			newlineSize = size
		}
		if newlineSize > 0 {
			flush()
			j += newlineSize
			continue
		}
		content = append(content, logical[j])
		sources = append(sources, sourceMap[j])
		j++
	}
	flush()
	return parts
}

func leadingLiteralWhitespace(content []byte) []byte {
	end := 0
	for end < len(content) {
		r, size := utf8.DecodeRune(content[end:])
		if !isLiteralWhitespaceRune(r) {
			break
		}
		end += size
	}
	return content[:end]
}

func indentationError(line multiLinePart, prefix []byte, mapPosition func(int) Position) *ParseError {
	pi := 0
	li := 0
	for pi < len(prefix) {
		pr, ps := utf8.DecodeRune(prefix[pi:])
		if li >= len(line.content) {
			idx := len(line.source) - 1
			if idx < 0 {
				idx = 0
			}
			return newParseError(mapPosition(line.source[idx]), "bad-indent",
				"multi-line string line is shorter than the closing indentation prefix")
		}
		lr, ls := utf8.DecodeRune(line.content[li:])
		if !isLiteralWhitespaceRune(lr) {
			return newParseError(mapPosition(line.source[li]), "bad-indent",
				"multi-line string non-blank line does not start with the exact closing indentation prefix")
		}
		if lr != pr {
			return newParseError(mapPosition(line.source[li]), "bad-indent",
				"multi-line string indentation codepoints do not exactly match the closing prefix")
		}
		pi += ps
		li += ls
	}
	return newParseError(mapPosition(line.source[0]), "bad-indent",
		"multi-line string indentation does not match the closing prefix")
}

func dedentMultiLine(raw []byte, mapPosition func(int) Position, resolveWS bool) ([]byte, []int, *ParseError) {
	logical := raw
	logicalMap := make([]int, len(raw))
	for i := range logicalMap {
		logicalMap[i] = i
	}
	if resolveWS {
		logical, logicalMap = resolveWhitespaceEscapes(raw)
	}
	parts := splitMultiLineParts(logical, logicalMap)
	if len(parts) < 2 {
		return nil, nil, newParseError(mapPosition(0), "bad-multiline",
			"multi-line string must contain the newline after the opening delimiter")
	}
	closing := parts[len(parts)-1]
	for i := 0; i < len(closing.content); {
		r, size := utf8.DecodeRune(closing.content[i:])
		if !isLiteralWhitespaceRune(r) {
			idx := closing.source[i]
			return nil, nil, newParseError(mapPosition(idx), "bad-closing-indent",
				"closing line of a multi-line string must contain only whitespace before the closing quotes")
		}
		i += size
	}
	prefix := closing.content

	var output []byte
	var outputMap []int
	intermediate := parts[1 : len(parts)-1]
	for lineIndex, line := range intermediate {
		lead := leadingLiteralWhitespace(line.content)
		if len(lead) == len(line.content) {
			continue
		}
		if len(prefix) > 0 && !hasExactPrefix(line.content, prefix) {
			return nil, nil, indentationError(line, prefix, mapPosition)
		}
		stripped := line.content[len(prefix):]
		strippedMap := line.source[len(prefix):]
		output = append(output, stripped...)
		outputMap = append(outputMap, strippedMap...)
		if lineIndex < len(intermediate)-1 {
			output = append(output, '\n')
			outputMap = append(outputMap, -1)
		}
	}
	return output, outputMap, nil
}

func hasExactPrefix(content, prefix []byte) bool {
	if len(content) < len(prefix) {
		return false
	}
	for i := range prefix {
		if content[i] != prefix[i] {
			return false
		}
	}
	return true
}

func decodeEscapesMapped(data []byte, sourceMap []int, mapPosition func(int) Position) (string, *ParseError) {
	var builder strings.Builder
	for i := 0; i < len(data); {
		if data[i] != '\\' {
			builder.WriteByte(data[i])
			i++
			continue
		}
		rawIndex := -1
		if i < len(sourceMap) {
			rawIndex = sourceMap[i]
		}
		at := Position{Offset: i}
		if rawIndex >= 0 {
			at = mapPosition(rawIndex)
		}
		if i+1 >= len(data) {
			return "", newParseError(at, "bad-escape", "unterminated backslash escape")
		}
		escaped := data[i+1]
		switch escaped {
		case 'n':
			builder.WriteByte('\n')
			i += 2
		case 'r':
			builder.WriteByte('\r')
			i += 2
		case 't':
			builder.WriteByte('\t')
			i += 2
		case 'b':
			builder.WriteByte('\b')
			i += 2
		case 'f':
			builder.WriteByte('\f')
			i += 2
		case 's':
			builder.WriteByte(' ')
			i += 2
		case '\\':
			builder.WriteByte('\\')
			i += 2
		case '"':
			builder.WriteByte('"')
			i += 2
		case 'u':
			runeValue, next, err := decodeUnicodeEscape(data, i)
			if err != nil {
				return "", newParseError(at, "bad-unicode-escape", err.Error())
			}
			builder.WriteRune(runeValue)
			i = next
		default:
			if r, _ := utf8.DecodeRune(data[i+1:]); isLiteralWhitespaceRune(r) {
				i++
				for i < len(data) {
					wr, ws := utf8.DecodeRune(data[i:])
					if !isLiteralWhitespaceRune(wr) {
						break
					}
					i += ws
				}
				continue
			}
			return "", newParseError(at, "bad-escape", fmtEscape(escaped))
		}
	}
	return builder.String(), nil
}

func fmtEscape(b byte) string {
	return "invalid string escape \\" + string(b)
}

func decodeUnicodeEscape(data []byte, start int) (rune, int, error) {
	if start+2 < len(data) && data[start+2] == '{' {
		end := -1
		for j := start + 3; j < len(data); j++ {
			if data[j] == '}' {
				end = j
				break
			}
			if !isHexByte(data[j]) {
				return 0, start, strconv.ErrSyntax
			}
		}
		if end < 0 || end-start-3 == 0 || end-start-3 > 6 {
			return 0, start, strconv.ErrSyntax
		}
		value, err := strconv.ParseUint(string(data[start+3:end]), 16, 32)
		if err != nil {
			return 0, start, err
		}
		r := rune(value)
		if r > 0x10FFFF || utf8.RuneError == r || isSurrogate(r) {
			return 0, start, strconv.ErrRange
		}
		return r, end + 1, nil
	}
	if start+5 < len(data) {
		hex := string(data[start+2 : start+6])
		for _, c := range hex {
			if !isHexByte(byte(c)) {
				return 0, start, strconv.ErrSyntax
			}
		}
		value, err := strconv.ParseUint(hex, 16, 32)
		if err != nil {
			return 0, start, err
		}
		r := rune(value)
		if isSurrogate(r) {
			return 0, start, strconv.ErrRange
		}
		return r, start + 6, nil
	}
	return 0, start, strconv.ErrSyntax
}

func isHexByte(b byte) bool {
	return b >= '0' && b <= '9' || b >= 'a' && b <= 'f' || b >= 'A' && b <= 'F'
}

func isSurrogate(r rune) bool {
	return r >= 0xD800 && r <= 0xDFFF
}
