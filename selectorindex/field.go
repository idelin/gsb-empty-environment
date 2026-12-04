package selectorindex

import (
	"fmt"
	"reflect"
	"strconv"
	"strings"
)

// FieldOperator identifies a field selector comparison operator.
type FieldOperator string

const (
	FieldOpEqual       FieldOperator = "="
	FieldOpDoubleEqual FieldOperator = "=="
	FieldOpNotEqual    FieldOperator = "!="
)

// FieldRequirement is one parsed FieldSelector condition.
type FieldRequirement struct {
	Path     string
	Segments []string
	Operator FieldOperator
	Value    string
	Position int
}

// String renders canonical field selector syntax.
func (r FieldRequirement) String() string {
	return r.Path + string(r.Operator) + r.Value
}

// FieldSelector is a parsed conjunction of dotted-path field conditions.
type FieldSelector struct {
	raw          string
	Requirements []FieldRequirement
}

// ParseFieldSelector parses a comma-separated field selector. Equality and
// inequality operators are supported; "==" is accepted as an alias for "=".
func ParseFieldSelector(input string) (*FieldSelector, error) {
	if strings.TrimSpace(input) == "" {
		return &FieldSelector{raw: input}, nil
	}

	parser := &tokenParser{tokens: tokenizeSelector(input)}
	requirements := make([]FieldRequirement, 0, 4)
	for {
		if parser.peek().kind == tokenEOF {
			break
		}
		requirement, err := parseFieldRequirement(parser)
		if err != nil {
			return nil, err
		}
		requirements = append(requirements, requirement)

		if parser.peek().kind == tokenComma {
			parser.next()
			if parser.peek().kind == tokenEOF {
				return nil, parseErrorf(parser.peek().pos, "field selector must not end with a comma")
			}
			continue
		}
		if parser.peek().kind != tokenEOF {
			tok := parser.peek()
			return nil, parseErrorf(tok.pos, "unexpected token %q after field requirement", tok.text)
		}
	}
	return &FieldSelector{raw: input, Requirements: requirements}, nil
}

// Raw returns the original field selector text.
func (s *FieldSelector) Raw() string {
	if s == nil {
		return ""
	}
	return s.raw
}

// Clone copies the selector and its path segment slice.
func (s *FieldSelector) Clone() *FieldSelector {
	if s == nil {
		return nil
	}
	requirements := make([]FieldRequirement, len(s.Requirements))
	for i, requirement := range s.Requirements {
		requirement.Segments = append([]string(nil), requirement.Segments...)
		requirements[i] = requirement
	}
	return &FieldSelector{raw: s.raw, Requirements: requirements}
}

// String reconstructs canonical field selector text.
func (s *FieldSelector) String() string {
	if s == nil || len(s.Requirements) == 0 {
		return ""
	}
	parts := make([]string, 0, len(s.Requirements))
	for _, requirement := range s.Requirements {
		parts = append(parts, requirement.String())
	}
	return strings.Join(parts, ",")
}

// Matches evaluates the selector against a flattened dotted-path field map.
// Equality requires the path to exist; inequality matches a missing path or
// a different scalar value, matching field-selector filtering semantics.
func (s *FieldSelector) Matches(fields map[string]string) bool {
	if s == nil {
		return true
	}
	for i := range s.Requirements {
		if !s.Requirements[i].matches(fields) {
			return false
		}
	}
	return true
}

// MatchesSource resolves dotted paths against maps or typed structs and then
// evaluates the selector. The engine normally uses FlattenFields and Matches.
func (s *FieldSelector) MatchesSource(source any) bool {
	if s == nil {
		return true
	}
	for i := range s.Requirements {
		requirement := s.Requirements[i]
		value, ok := ResolveFieldPath(source, requirement.Path)
		switch requirement.Operator {
		case FieldOpEqual, FieldOpDoubleEqual:
			if !ok || value != requirement.Value {
				return false
			}
		case FieldOpNotEqual:
			if ok && value == requirement.Value {
				return false
			}
		}
	}
	return true
}

func (r FieldRequirement) matches(fields map[string]string) bool {
	value, ok := fields[r.Path]
	switch r.Operator {
	case FieldOpEqual, FieldOpDoubleEqual:
		return ok && value == r.Value
	case FieldOpNotEqual:
		return !ok || value != r.Value
	default:
		return false
	}
}

func parseFieldRequirement(parser *tokenParser) (FieldRequirement, error) {
	pathToken := parser.next()
	if pathToken.kind != tokenIdent {
		return FieldRequirement{}, parseErrorf(pathToken.pos, "expected field path")
	}
	if err := ValidateFieldPath(pathToken.text); err != nil {
		return FieldRequirement{}, &ParseError{Position: pathToken.pos, Message: err.Error()}
	}

	operatorToken := parser.next()
	var operator FieldOperator
	switch operatorToken.kind {
	case tokenEq:
		operator = FieldOpEqual
	case tokenDoubleEq:
		operator = FieldOpDoubleEqual
	case tokenNotEq:
		operator = FieldOpNotEqual
	default:
		return FieldRequirement{}, parseErrorf(operatorToken.pos, "expected '=' or '!=' after field path %q", pathToken.text)
	}

	valueToken := parser.peek()
	var value string
	if valueToken.kind == tokenIdent {
		parser.next()
		value = valueToken.text
	} else if valueToken.kind == tokenComma || valueToken.kind == tokenEOF {
		value = ""
	} else {
		return FieldRequirement{}, parseErrorf(valueToken.pos, "expected field value")
	}

	return FieldRequirement{
		Path:     pathToken.text,
		Segments: strings.Split(pathToken.text, "."),
		Operator: operator,
		Value:    value,
		Position: pathToken.pos,
	}, nil
}

// ResolveFieldPath reads a dotted path from a flattened map, nested map,
// pointer, or exported struct. JSON tags and case-insensitive field names are
// accepted for struct traversal.
func ResolveFieldPath(source any, path string) (string, bool) {
	if source == nil || path == "" {
		return "", false
	}
	value := reflect.ValueOf(source)
	if scalar, ok := scalarReflectValue(value); ok {
		return scalar, true
	}

	if value.Kind() == reflect.Map && value.Type().Key().Kind() == reflect.String {
		exact := value.MapIndex(reflect.ValueOf(path))
		if exact.IsValid() {
			if scalar, ok := scalarReflectValue(exact); ok {
				return scalar, true
			}
		}
	}

	for _, segment := range strings.Split(path, ".") {
		for value.IsValid() && (value.Kind() == reflect.Pointer || value.Kind() == reflect.Interface) {
			if value.IsNil() {
				return "", false
			}
			value = value.Elem()
		}
		if !value.IsValid() {
			return "", false
		}

		switch value.Kind() {
		case reflect.Map:
			if value.Type().Key().Kind() != reflect.String {
				return "", false
			}
			next := value.MapIndex(reflect.ValueOf(segment))
			if !next.IsValid() {
				return "", false
			}
			value = next
		case reflect.Struct:
			next := findStructField(value, segment)
			if !next.IsValid() {
				return "", false
			}
			value = next
		default:
			return "", false
		}
	}
	return scalarReflectValue(value)
}

func findStructField(structValue reflect.Value, name string) reflect.Value {
	structType := structValue.Type()
	for index := 0; index < structType.NumField(); index++ {
		field := structType.Field(index)
		if !field.IsExported() {
			continue
		}
		if tag := strings.Split(field.Tag.Get("json"), ",")[0]; tag != "" && tag != "-" {
			if tag == name {
				return structValue.Field(index)
			}
		}
		if field.Name == name || strings.EqualFold(field.Name, name) {
			return structValue.Field(index)
		}
	}
	return reflect.Value{}
}

func scalarReflectValue(value reflect.Value) (string, bool) {
	for value.IsValid() && (value.Kind() == reflect.Pointer || value.Kind() == reflect.Interface) {
		if value.IsNil() {
			return "", false
		}
		value = value.Elem()
	}
	if !value.IsValid() {
		return "", false
	}

	switch value.Kind() {
	case reflect.String:
		return value.String(), true
	case reflect.Bool:
		return strconv.FormatBool(value.Bool()), true
	case reflect.Int, reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int64:
		return strconv.FormatInt(value.Int(), 10), true
	case reflect.Uint, reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint64:
		return strconv.FormatUint(value.Uint(), 10), true
	case reflect.Float32, reflect.Float64:
		return strconv.FormatFloat(value.Float(), 'g', -1, 64), true
	default:
		if value.CanInterface() {
			if stringer, ok := value.Interface().(fmt.Stringer); ok {
				return stringer.String(), true
			}
		}
		return "", false
	}
}

// FlattenFields converts nested maps and structs into dotted-path string
// values suitable for building field inverted indexes.
func FlattenFields(source any) map[string]string {
	result := make(map[string]string)
	flattenFieldValue("", reflect.ValueOf(source), result)
	return result
}

func flattenFieldValue(prefix string, value reflect.Value, result map[string]string) {
	if !value.IsValid() {
		return
	}
	for value.Kind() == reflect.Pointer || value.Kind() == reflect.Interface {
		if value.IsNil() {
			return
		}
		value = value.Elem()
	}

	switch value.Kind() {
	case reflect.Map:
		if value.Type().Key().Kind() != reflect.String {
			return
		}
		iter := value.MapRange()
		for iter.Next() {
			key := iter.Key().String()
			path := joinFieldPath(prefix, key)
			flattenFieldValue(path, iter.Value(), result)
		}
	case reflect.Struct:
		structType := value.Type()
		for index := 0; index < structType.NumField(); index++ {
			field := structType.Field(index)
			if !field.IsExported() {
				continue
			}
			name := strings.Split(field.Tag.Get("json"), ",")[0]
			if name == "-" {
				continue
			}
			if name == "" {
				name = lowerFirstCamel(field.Name)
			}
			path := joinFieldPath(prefix, name)
			flattenFieldValue(path, value.Field(index), result)
		}
	default:
		if scalar, ok := scalarReflectValue(value); ok {
			result[prefix] = scalar
		}
	}
}

func joinFieldPath(prefix, segment string) string {
	if prefix == "" {
		return segment
	}
	return prefix + "." + segment
}

func lowerFirstCamel(value string) string {
	if value == "" {
		return value
	}
	return strings.ToLower(value[:1]) + value[1:]
}
