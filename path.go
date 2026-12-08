package jsonstream

import (
	"bytes"
	"errors"
	"fmt"
	"strconv"
	"unicode/utf8"
)

// PathSegment is one element of the concrete path currently being parsed.
// For object segments, KeyBytes are stored in Extractor.PathBuffer at
// KeyStart with KeyLen bytes. For array segments, Index is valid.
type PathSegment struct {
	Object   bool
	Start    int
	KeyStart int
	KeyLen   int
	Index    int
}

type pathStepKind uint8

const (
	pathKey pathStepKind = iota
	pathIndex
	pathWildcard
	pathRecursive
)

type pathStep struct {
	kind  pathStepKind
	key   []byte
	index int
}

// Path is a compiled subset of JSONPath-style expressions:
//
//	$                 root value
//	$.field           exact object field
//	$.field.sub       nested object fields
//	$["field"]        quoted object field
//	$[0]              exact array element
//	$[*] or $.*       any object field or array element
//	$..field          field at any descendant depth
//	$..*              every descendant path
type Path struct {
	Expression string
	steps      []pathStep
}

// ParsePath compiles a path expression.
func ParsePath(expression string) (*Path, error) {
	if expression == "" || expression[0] != '$' {
		return nil, &PathError{Expression: expression, Offset: 0, Message: "expression must start with '$'"}
	}

	compiled := &Path{Expression: expression}
	i := 1
	for i < len(expression) {
		switch expression[i] {
		case '.':
			i++
			if i < len(expression) && expression[i] == '.' {
				i++
				compiled.steps = append(compiled.steps, pathStep{kind: pathRecursive})
			}

			key, next, err := parsePathName(expression, i)
			if err != nil {
				return nil, err
			}
			if string(key) == "*" {
				compiled.steps = append(compiled.steps, pathStep{kind: pathWildcard})
			} else {
				compiled.steps = append(compiled.steps, pathStep{kind: pathKey, key: key})
			}
			i = next

		case '[':
			end := bytes.IndexByte([]byte(expression[i+1:]), ']')
			if end < 0 {
				return nil, &PathError{Expression: expression, Offset: i, Message: "missing closing ']'"}
			}
			end += i + 1
			content := expression[i+1 : end]
			content = trimPathSpaces(content)

			switch {
			case content == "*":
				compiled.steps = append(compiled.steps, pathStep{kind: pathWildcard})
			case isDecimalIndex(content):
				index := 0
				for _, ch := range content {
					index = index*10 + int(ch-'0')
				}
				compiled.steps = append(compiled.steps, pathStep{kind: pathIndex, index: index})
			case len(content) >= 2 && content[0] == '"' && content[len(content)-1] == '"':
				key, err := decodePathQuotedKey(content)
				if err != nil {
					return nil, &PathError{Expression: expression, Offset: i + 1, Message: err.Error()}
				}
				compiled.steps = append(compiled.steps, pathStep{kind: pathKey, key: key})
			default:
				return nil, &PathError{
					Expression: expression,
					Offset:     i + 1,
					Message:    "bracket segment must be '*', a non-negative integer, or a quoted string",
				}
			}
			i = end + 1

		default:
			return nil, &PathError{
				Expression: expression,
				Offset:     i,
				Message:    "expected '.' or '[' after path segment",
			}
		}
	}

	return compiled, nil
}

// Matches reports whether the concrete segment path matches the expression.
// pathBuffer is the reusable canonical path buffer owned by Extractor.
func (p *Path) Matches(segments []PathSegment, pathBuffer []byte) bool {
	return matchPathSteps(p.steps, 0, segments, pathBuffer)
}

func matchPathSteps(steps []pathStep, stepIndex int, segments []PathSegment, pathBuffer []byte) bool {
	if stepIndex == len(steps) {
		return len(segments) == 0
	}

	step := steps[stepIndex]
	switch step.kind {
	case pathRecursive:
		for consumed := 0; consumed <= len(segments); consumed++ {
			if matchPathSteps(steps, stepIndex+1, segments[consumed:], pathBuffer) {
				return true
			}
		}
		return false

	case pathWildcard:
		if len(segments) == 0 {
			return false
		}
		return matchPathSteps(steps, stepIndex+1, segments[1:], pathBuffer)

	case pathIndex:
		if len(segments) == 0 || segments[0].Object || segments[0].Index != step.index {
			return false
		}
		return matchPathSteps(steps, stepIndex+1, segments[1:], pathBuffer)

	case pathKey:
		if len(segments) == 0 || !segments[0].Object {
			return false
		}
		segment := segments[0]
		key := pathBuffer[segment.KeyStart : segment.KeyStart+segment.KeyLen]
		if !bytes.Equal(key, step.key) {
			return false
		}
		return matchPathSteps(steps, stepIndex+1, segments[1:], pathBuffer)
	}

	return false
}

func parsePathName(expression string, start int) ([]byte, int, error) {
	if start >= len(expression) {
		return nil, start, &PathError{Expression: expression, Offset: start, Message: "expected field name"}
	}

	end := start
	for end < len(expression) {
		ch := expression[end]
		if ch == '.' || ch == '[' {
			break
		}
		end++
	}
	name := expression[start:end]
	if name == "" {
		return nil, end, &PathError{Expression: expression, Offset: start, Message: "empty field name"}
	}
	return []byte(name), end, nil
}

func isDecimalIndex(value string) bool {
	if value == "" {
		return false
	}
	for i := 0; i < len(value); i++ {
		if value[i] < '0' || value[i] > '9' {
			return false
		}
	}
	return true
}

func trimPathSpaces(value string) string {
	start := 0
	end := len(value)
	for start < end && (value[start] == ' ' || value[start] == '\t') {
		start++
	}
	for end > start && (value[end-1] == ' ' || value[end-1] == '\t') {
		end--
	}
	return value[start:end]
}

func decodePathQuotedKey(token string) ([]byte, error) {
	decoded := make([]byte, 0, len(token)-2)
	for i := 1; i < len(token)-1; i++ {
		ch := token[i]
		if ch != '\\' {
			decoded = append(decoded, ch)
			continue
		}
		i++
		if i >= len(token)-1 {
			return nil, errors.New("truncated escape in quoted path key")
		}
		switch token[i] {
		case '"':
			decoded = append(decoded, '"')
		case '\\':
			decoded = append(decoded, '\\')
		case '/':
			decoded = append(decoded, '/')
		case 'b':
			decoded = append(decoded, '\b')
		case 'f':
			decoded = append(decoded, '\f')
		case 'n':
			decoded = append(decoded, '\n')
		case 'r':
			decoded = append(decoded, '\r')
		case 't':
			decoded = append(decoded, '\t')
		case 'u':
			if i+4 >= len(token)-1 {
				return nil, errors.New("truncated Unicode escape in path key")
			}
			value, ok := parseHex4(token[i+1 : i+5])
			if !ok {
				return nil, errors.New("invalid Unicode escape in path key")
			}
			i += 4
			var encoded [4]byte
			n := utf8.EncodeRune(encoded[:], rune(value))
			decoded = append(decoded, encoded[:n]...)
		default:
			return nil, fmt.Errorf("invalid path key escape \\%c", token[i])
		}
	}
	return decoded, nil
}

// PathError is returned for an invalid registered path expression.
type PathError struct {
	Expression string
	Offset     int
	Message    string
}

func (e *PathError) Error() string {
	return "jsonstream: invalid path expression " + strconv.Quote(e.Expression) +
		" at offset " + strconv.Itoa(e.Offset) + ": " + e.Message
}
