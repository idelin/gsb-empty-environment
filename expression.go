package workflow

import (
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"reflect"
	"strconv"
	"strings"
	"unicode"
)

// EvalContext supplies the values visible to an expression. Node state
// references use the form "A.Succeeded"; output references use paths such as
// "A.outputs.items" or the Argo-style "tasks.A.outputs.parameters.items".
type EvalContext struct {
	States         map[string]NodeState
	Outputs        map[string]interface{}
	Parameters     map[string]interface{}
	NodeParameters map[string]interface{}
}

// Expression is a parsed, reusable condition or dependency expression.
type Expression struct {
	source string
	root   exprNode
	refs   []string
}

// ParseExpression parses boolean/comparison expressions with &&, ||, !,
// parentheses, string/number/boolean/null literals, and dotted references.
// Template markers ({{ ... }}) are accepted and ignored as delimiters.
func ParseExpression(source string) (*Expression, error) {
	normalized := normalizeTemplateMarkers(source)
	if strings.TrimSpace(normalized) == "" {
		return nil, errors.New("expression is empty")
	}
	tokens, err := lexExpression(normalized)
	if err != nil {
		return nil, err
	}
	p := &exprParser{tokens: tokens}
	root, err := p.parseOr()
	if err != nil {
		return nil, err
	}
	if p.peek().kind != tokenEOF {
		return nil, fmt.Errorf("unexpected token %q at position %d", p.peek().text, p.peek().pos)
	}
	return &Expression{
		source: source,
		root:   root,
		refs:   append([]string(nil), p.refs...),
	}, nil
}

// Source returns the expression exactly as supplied.
func (e *Expression) Source() string {
	if e == nil {
		return ""
	}
	return e.source
}

// References returns every dotted reference encountered in the expression.
func (e *Expression) References() []string {
	if e == nil {
		return nil
	}
	return append([]string(nil), e.refs...)
}

// Evaluate returns the expression value.
func (e *Expression) Evaluate(ctx EvalContext) (interface{}, error) {
	if e == nil || e.root == nil {
		return nil, errors.New("nil expression")
	}
	return e.root.eval(ctx)
}

// EvalBool evaluates an expression using workflow-style truthiness. Strings
// "false", "no", "off", "0", and empty values are false.
func (e *Expression) EvalBool(ctx EvalContext) (bool, error) {
	value, err := e.Evaluate(ctx)
	if err != nil {
		return false, err
	}
	return truthy(value), nil
}

// Truthy applies the engine's coercion rules to a condition value.
func Truthy(value interface{}) bool {
	return truthy(value)
}

// ListItems converts a withParam value to a fan-out item list. The value may
// be a slice/array, a JSON array string, nil (treated as an empty list), or a
// map containing an "items" field.
func ListItems(value interface{}) ([]interface{}, error) {
	if value == nil {
		return []interface{}{}, nil
	}
	switch v := value.(type) {
	case string:
		text := strings.TrimSpace(v)
		if text == "" {
			return []interface{}{}, nil
		}
		var items []interface{}
		if err := json.Unmarshal([]byte(text), &items); err != nil {
			return nil, fmt.Errorf("withParam string is not a JSON array: %w", err)
		}
		if items == nil {
			items = []interface{}{}
		}
		return items, nil
	case []interface{}:
		return append([]interface{}(nil), v...), nil
	case json.RawMessage:
		var items []interface{}
		if err := json.Unmarshal(v, &items); err != nil {
			return nil, fmt.Errorf("withParam JSON is not an array: %w", err)
		}
		return items, nil
	case []byte:
		var items []interface{}
		if err := json.Unmarshal(v, &items); err != nil {
			return nil, fmt.Errorf("withParam JSON is not an array: %w", err)
		}
		if items == nil {
			items = []interface{}{}
		}
		return items, nil
	}

	rv := indirectValue(reflect.ValueOf(value))
	if !rv.IsValid() {
		return []interface{}{}, nil
	}
	if rv.Kind() == reflect.Map {
		for _, key := range []string{"items", "Items", "values", "Values"} {
			candidate := rv.MapIndex(reflect.ValueOf(key))
			if candidate.IsValid() && candidate.Interface() != nil {
				return ListItems(candidate.Interface())
			}
		}
	}
	if rv.Kind() == reflect.Slice || rv.Kind() == reflect.Array {
		items := make([]interface{}, rv.Len())
		for i := 0; i < rv.Len(); i++ {
			items[i] = rv.Index(i).Interface()
		}
		if items == nil {
			items = []interface{}{}
		}
		return items, nil
	}
	return nil, fmt.Errorf("withParam value has type %T, want an array", value)
}

func normalizeTemplateMarkers(source string) string {
	replacer := strings.NewReplacer("{{", " ", "}}", " ")
	return replacer.Replace(source)
}

type tokenKind int

const (
	tokenEOF tokenKind = iota
	tokenPath
	tokenString
	tokenNumber
	tokenBool
	tokenNull
	tokenAnd
	tokenOr
	tokenNot
	tokenEQ
	tokenNEQ
	tokenGT
	tokenGTE
	tokenLT
	tokenLTE
	tokenLParen
	tokenRParen
)

type exprToken struct {
	kind tokenKind
	text string
	pos  int
}

func lexExpression(source string) ([]exprToken, error) {
	tokens := make([]exprToken, 0, 32)
	for i := 0; i < len(source); {
		r := rune(source[i])
		if unicode.IsSpace(r) {
			i++
			continue
		}
		start := i
		switch source[i] {
		case '&':
			if i+1 < len(source) && source[i+1] == '&' {
				tokens = append(tokens, exprToken{kind: tokenAnd, text: "&&", pos: start})
				i += 2
				continue
			}
			return nil, fmt.Errorf("unexpected '&' at position %d", i)
		case '|':
			if i+1 < len(source) && source[i+1] == '|' {
				tokens = append(tokens, exprToken{kind: tokenOr, text: "||", pos: start})
				i += 2
				continue
			}
			return nil, fmt.Errorf("unexpected '|' at position %d", i)
		case '!':
			if i+1 < len(source) && source[i+1] == '=' {
				tokens = append(tokens, exprToken{kind: tokenNEQ, text: "!=", pos: start})
				i += 2
			} else {
				tokens = append(tokens, exprToken{kind: tokenNot, text: "!", pos: start})
				i++
			}
			continue
		case '=':
			if i+1 < len(source) && source[i+1] == '=' {
				tokens = append(tokens, exprToken{kind: tokenEQ, text: "==", pos: start})
				i += 2
				continue
			}
			return nil, fmt.Errorf("unexpected '=' at position %d", i)
		case '>':
			if i+1 < len(source) && source[i+1] == '=' {
				tokens = append(tokens, exprToken{kind: tokenGTE, text: ">=", pos: start})
				i += 2
			} else {
				tokens = append(tokens, exprToken{kind: tokenGT, text: ">", pos: start})
				i++
			}
			continue
		case '<':
			if i+1 < len(source) && source[i+1] == '=' {
				tokens = append(tokens, exprToken{kind: tokenLTE, text: "<=", pos: start})
				i += 2
			} else {
				tokens = append(tokens, exprToken{kind: tokenLT, text: "<", pos: start})
				i++
			}
			continue
		case '(':
			tokens = append(tokens, exprToken{kind: tokenLParen, text: "(", pos: start})
			i++
			continue
		case ')':
			tokens = append(tokens, exprToken{kind: tokenRParen, text: ")", pos: start})
			i++
			continue
		case '\'', '"':
			quote := source[i]
			i++
			var b strings.Builder
			for i < len(source) && source[i] != quote {
				if source[i] == '\\' && i+1 < len(source) {
					i++
					switch source[i] {
					case 'n':
						b.WriteByte('\n')
					case 'r':
						b.WriteByte('\r')
					case 't':
						b.WriteByte('\t')
					default:
						b.WriteByte(source[i])
					}
					i++
					continue
				}
				b.WriteByte(source[i])
				i++
			}
			if i >= len(source) {
				return nil, fmt.Errorf("unterminated string at position %d", start)
			}
			i++
			tokens = append(tokens, exprToken{kind: tokenString, text: b.String(), pos: start})
			continue
		}

		if isDigit(source[i]) {
			i++
			for i < len(source) && (isDigit(source[i]) || source[i] == '.') {
				i++
			}
			tokens = append(tokens, exprToken{kind: tokenNumber, text: source[start:i], pos: start})
			continue
		}
		if isPathStart(source[i]) {
			i++
			for i < len(source) && isPathContinue(source[i]) {
				i++
			}
			text := source[start:i]
			kind := tokenPath
			switch strings.ToLower(text) {
			case "true", "false":
				kind = tokenBool
			case "null", "nil":
				kind = tokenNull
			}
			tokens = append(tokens, exprToken{kind: kind, text: text, pos: start})
			continue
		}
		return nil, fmt.Errorf("unexpected character %q at position %d", source[i], i)
	}
	tokens = append(tokens, exprToken{kind: tokenEOF, pos: len(source)})
	return tokens, nil
}

func isDigit(b byte) bool {
	return b >= '0' && b <= '9'
}

func isPathStart(b byte) bool {
	return b == '_' || b == '$' || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z')
}

func isPathContinue(b byte) bool {
	return isPathStart(b) || isDigit(b) || b == '.' || b == '-' || b == '[' || b == ']'
}

type exprParser struct {
	tokens []exprToken
	index  int
	refs   []string
}

func (p *exprParser) peek() exprToken {
	if p.index >= len(p.tokens) {
		return exprToken{kind: tokenEOF}
	}
	return p.tokens[p.index]
}

func (p *exprParser) take() exprToken {
	token := p.peek()
	if p.index < len(p.tokens) {
		p.index++
	}
	return token
}

func (p *exprParser) parseOr() (exprNode, error) {
	left, err := p.parseAnd()
	if err != nil {
		return nil, err
	}
	for p.peek().kind == tokenOr {
		p.take()
		right, err := p.parseAnd()
		if err != nil {
			return nil, err
		}
		left = binaryExpr{op: tokenOr, left: left, right: right}
	}
	return left, nil
}

func (p *exprParser) parseAnd() (exprNode, error) {
	left, err := p.parseEquality()
	if err != nil {
		return nil, err
	}
	for p.peek().kind == tokenAnd {
		p.take()
		right, err := p.parseEquality()
		if err != nil {
			return nil, err
		}
		left = binaryExpr{op: tokenAnd, left: left, right: right}
	}
	return left, nil
}

func (p *exprParser) parseEquality() (exprNode, error) {
	left, err := p.parseComparison()
	if err != nil {
		return nil, err
	}
	for p.peek().kind == tokenEQ || p.peek().kind == tokenNEQ {
		op := p.take().kind
		right, err := p.parseComparison()
		if err != nil {
			return nil, err
		}
		left = binaryExpr{op: op, left: left, right: right}
	}
	return left, nil
}

func (p *exprParser) parseComparison() (exprNode, error) {
	left, err := p.parseUnary()
	if err != nil {
		return nil, err
	}
	for {
		op := p.peek().kind
		if op != tokenGT && op != tokenGTE && op != tokenLT && op != tokenLTE {
			break
		}
		p.take()
		right, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		left = binaryExpr{op: op, left: left, right: right}
	}
	return left, nil
}

func (p *exprParser) parseUnary() (exprNode, error) {
	if p.peek().kind == tokenNot {
		p.take()
		child, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		return unaryExpr{child: child}, nil
	}
	return p.parsePrimary()
}

func (p *exprParser) parsePrimary() (exprNode, error) {
	token := p.take()
	switch token.kind {
	case tokenString:
		return literalExpr{value: token.text}, nil
	case tokenNumber:
		number, err := strconv.ParseFloat(token.text, 64)
		if err != nil {
			return nil, fmt.Errorf("invalid number %q: %w", token.text, err)
		}
		return literalExpr{value: number}, nil
	case tokenBool:
		return literalExpr{value: strings.EqualFold(token.text, "true")}, nil
	case tokenNull:
		return literalExpr{value: nil}, nil
	case tokenPath:
		p.refs = append(p.refs, token.text)
		return pathExpr{path: token.text}, nil
	case tokenLParen:
		child, err := p.parseOr()
		if err != nil {
			return nil, err
		}
		if p.take().kind != tokenRParen {
			return nil, fmt.Errorf("missing ')' for '(' at position %d", token.pos)
		}
		return child, nil
	default:
		return nil, fmt.Errorf("expected a value at position %d, got %q", token.pos, token.text)
	}
}

type exprNode interface {
	eval(EvalContext) (interface{}, error)
}

type literalExpr struct {
	value interface{}
}

func (e literalExpr) eval(EvalContext) (interface{}, error) {
	return e.value, nil
}

type pathExpr struct {
	path string
}

func (e pathExpr) eval(ctx EvalContext) (interface{}, error) {
	return resolvePath(e.path, ctx)
}

type unaryExpr struct {
	child exprNode
}

func (e unaryExpr) eval(ctx EvalContext) (interface{}, error) {
	value, err := e.child.eval(ctx)
	if err != nil {
		return nil, err
	}
	return !truthy(value), nil
}

type binaryExpr struct {
	op    tokenKind
	left  exprNode
	right exprNode
}

func (e binaryExpr) eval(ctx EvalContext) (interface{}, error) {
	left, err := e.left.eval(ctx)
	if err != nil {
		return nil, err
	}
	switch e.op {
	case tokenAnd:
		if !truthy(left) {
			return false, nil
		}
		right, err := e.right.eval(ctx)
		if err != nil {
			return nil, err
		}
		return truthy(right), nil
	case tokenOr:
		if truthy(left) {
			return true, nil
		}
		right, err := e.right.eval(ctx)
		if err != nil {
			return nil, err
		}
		return truthy(right), nil
	}

	right, err := e.right.eval(ctx)
	if err != nil {
		return nil, err
	}
	switch e.op {
	case tokenEQ:
		return valuesEqual(left, right), nil
	case tokenNEQ:
		return !valuesEqual(left, right), nil
	case tokenGT, tokenGTE, tokenLT, tokenLTE:
		cmp, ok := compareValues(left, right)
		if !ok {
			return false, nil
		}
		switch e.op {
		case tokenGT:
			return cmp > 0, nil
		case tokenGTE:
			return cmp >= 0, nil
		case tokenLT:
			return cmp < 0, nil
		default:
			return cmp <= 0, nil
		}
	}
	return nil, fmt.Errorf("unsupported expression operator")
}

func resolvePath(path string, ctx EvalContext) (interface{}, error) {
	segments, err := splitExpressionPath(path)
	if err != nil {
		return nil, err
	}
	if len(segments) == 0 {
		return nil, errors.New("empty reference")
	}

	if segments[0] == "tasks" || segments[0] == "steps" {
		if len(segments) < 2 {
			return nil, fmt.Errorf("incomplete task reference %q", path)
		}
		segments = segments[1:]
	}

	if segments[0] == "workflow" {
		return resolveWorkflowPath(segments, ctx)
	}
	if segments[0] == "params" || segments[0] == "parameters" {
		return resolveParameters(segments[1:], ctx)
	}

	if _, ok := ctx.States[segments[0]]; ok {
		return resolveNodePath(segments, ctx)
	}
	if value, ok := ctx.NodeParameters[segments[0]]; ok {
		return digValue(value, segments[1:])
	}
	if value, ok := ctx.Parameters[segments[0]]; ok {
		return digValue(value, segments[1:])
	}
	if len(segments) > 1 {
		// An unresolved dotted path is almost always a typo in a task or
		// parameter reference. Returning an error avoids silently treating it
		// as true.
		return nil, fmt.Errorf("unresolved reference %q", path)
	}
	// Unquoted single words are accepted as string literals, matching common
	// when: "... == success" syntax.
	return segments[0], nil
}

func resolveWorkflowPath(segments []string, ctx EvalContext) (interface{}, error) {
	if len(segments) == 1 {
		return map[string]interface{}{"parameters": ctx.Parameters}, nil
	}
	switch segments[1] {
	case "parameters", "params":
		return resolveParameters(segments[2:], ctx)
	case "outputs":
		return nil, fmt.Errorf("workflow outputs are not available in this expression")
	default:
		return nil, fmt.Errorf("unresolved workflow reference %q", strings.Join(segments, "."))
	}
}

func resolveParameters(segments []string, ctx EvalContext) (interface{}, error) {
	if len(segments) == 0 {
		if ctx.NodeParameters != nil {
			merged := make(map[string]interface{}, len(ctx.Parameters)+len(ctx.NodeParameters))
			for k, v := range ctx.Parameters {
				merged[k] = v
			}
			for k, v := range ctx.NodeParameters {
				merged[k] = v
			}
			return merged, nil
		}
		return ctx.Parameters, nil
	}
	name := segments[0]
	if value, ok := ctx.NodeParameters[name]; ok {
		return digValue(value, segments[1:])
	}
	if value, ok := ctx.Parameters[name]; ok {
		return digValue(value, segments[1:])
	}
	return nil, fmt.Errorf("undeclared workflow parameter %q", name)
}

func resolveNodePath(segments []string, ctx EvalContext) (interface{}, error) {
	name := segments[0]
	state := ctx.States[name]
	if len(segments) == 1 {
		return string(state), nil
	}
	if suffixState, ok := parseStateName(segments[1]); ok {
		return state == suffixState, nil
	}
	output, exists := ctx.Outputs[name]
	if !exists {
		output = nil
	}
	rest := segments[1:]
	switch strings.ToLower(rest[0]) {
	case "output", "result":
		if len(rest) == 1 {
			return resultValue(output, rest[0]), nil
		}
		return digValue(resultValue(output, rest[0]), rest[1:])
	case "outputs":
		if len(rest) == 1 {
			return output, nil
		}
		rest = rest[1:]
		if len(rest) > 0 {
			switch strings.ToLower(rest[0]) {
			case "result":
				if len(rest) == 1 {
					return resultValue(output, "result"), nil
				}
				return digValue(resultValue(output, "result"), rest[1:])
			case "parameters", "params", "items":
				if len(rest) == 1 {
					return digValue(output, rest)
				}
				// Prefer the explicitly named output map, but fall back to a
				// flat output map for executor-friendly output shapes.
				if value, ok := digMap(output, rest[0]); ok {
					return digValue(value, rest[1:])
				}
				if strings.EqualFold(rest[0], "parameters") || strings.EqualFold(rest[0], "params") {
					return digValue(output, rest[1:])
				}
			}
		}
		return digValue(output, rest)
	default:
		return digValue(output, rest)
	}
}

func parseStateName(name string) (NodeState, bool) {
	for _, state := range []NodeState{
		StatePending, StateRunning, StateSucceeded, StateFailed, StateSkipped, StateOmitted,
	} {
		if strings.EqualFold(name, string(state)) {
			return state, true
		}
	}
	return "", false
}

func resultValue(output interface{}, key string) interface{} {
	if mapped, ok := digMap(output, key); ok {
		return mapped
	}
	if strings.EqualFold(key, "result") {
		return output
	}
	return nil
}

func splitExpressionPath(path string) ([]string, error) {
	parts := strings.Split(path, ".")
	segments := make([]string, 0, len(parts))
	for _, part := range parts {
		if part == "" {
			return nil, fmt.Errorf("invalid reference %q", path)
		}
		name := part
		if bracket := strings.IndexByte(part, '['); bracket >= 0 {
			if !strings.HasSuffix(part, "]") {
				return nil, fmt.Errorf("invalid index in reference %q", path)
			}
			name = part[:bracket]
			if name == "" {
				return nil, fmt.Errorf("invalid index in reference %q", path)
			}
			segments = append(segments, name, part[bracket+1:len(part)-1])
			continue
		}
		segments = append(segments, name)
	}
	return segments, nil
}

func digValue(value interface{}, segments []string) (interface{}, error) {
	current := value
	for _, segment := range segments {
		current = decodeJSONContainer(current)
		if current == nil {
			return nil, nil
		}
		rv := indirectValue(reflect.ValueOf(current))
		if !rv.IsValid() {
			return nil, nil
		}
		switch rv.Kind() {
		case reflect.Map:
			found := false
			iter := rv.MapRange()
			for iter.Next() {
				key, ok := iter.Key().Interface().(string)
				if !ok {
					continue
				}
				if key == segment {
					current = iter.Value().Interface()
					found = true
					break
				}
			}
			if !found {
				return nil, nil
			}
		case reflect.Slice, reflect.Array:
			index, err := strconv.Atoi(segment)
			if err != nil || index < 0 || index >= rv.Len() {
				return nil, nil
			}
			current = rv.Index(index).Interface()
		case reflect.Struct:
			field := rv.FieldByName(segment)
			if !field.IsValid() {
				fieldType := rv.Type()
				for i := 0; i < rv.NumField(); i++ {
					if strings.EqualFold(fieldType.Field(i).Name, segment) {
						field = rv.Field(i)
						break
					}
				}
				if !field.IsValid() {
					return nil, nil
				}
			}
			if !field.CanInterface() {
				return nil, nil
			}
			current = field.Interface()
		default:
			return nil, nil
		}
	}
	return current, nil
}

func digMap(value interface{}, key string) (interface{}, bool) {
	value = decodeJSONContainer(value)
	rv := indirectValue(reflect.ValueOf(value))
	if !rv.IsValid() || rv.Kind() != reflect.Map {
		return nil, false
	}
	iter := rv.MapRange()
	for iter.Next() {
		k, ok := iter.Key().Interface().(string)
		if ok && k == key {
			return iter.Value().Interface(), true
		}
	}
	return nil, false
}

func decodeJSONContainer(value interface{}) interface{} {
	switch typed := value.(type) {
	case json.RawMessage:
		var decoded interface{}
		if err := json.Unmarshal(typed, &decoded); err == nil {
			return decoded
		}
	case []byte:
		var decoded interface{}
		if err := json.Unmarshal(typed, &decoded); err == nil {
			return decoded
		}
	}
	return value
}

func indirectValue(value reflect.Value) reflect.Value {
	for value.IsValid() && (value.Kind() == reflect.Interface || value.Kind() == reflect.Pointer) {
		if value.IsNil() {
			return reflect.Value{}
		}
		value = value.Elem()
	}
	return value
}

func truthy(value interface{}) bool {
	if value == nil {
		return false
	}
	switch v := value.(type) {
	case bool:
		return v
	case string:
		switch strings.ToLower(strings.TrimSpace(v)) {
		case "", "false", "no", "off", "0", "null", "nil":
			return false
		default:
			return true
		}
	case int:
		return v != 0
	case int8:
		return v != 0
	case int16:
		return v != 0
	case int32:
		return v != 0
	case int64:
		return v != 0
	case uint:
		return v != 0
	case uint8:
		return v != 0
	case uint16:
		return v != 0
	case uint32:
		return v != 0
	case uint64:
		return v != 0
	case float32:
		return v != 0 && !math.IsNaN(float64(v))
	case float64:
		return v != 0 && !math.IsNaN(v)
	case NodeState:
		return v != ""
	}
	rv := indirectValue(reflect.ValueOf(value))
	if !rv.IsValid() {
		return false
	}
	switch rv.Kind() {
	case reflect.Slice, reflect.Array, reflect.Map:
		return rv.Len() > 0
	default:
		return true
	}
}

func valuesEqual(left, right interface{}) bool {
	if lf, lok := numericValue(left); lok {
		if rf, rok := numericValue(right); rok {
			return lf == rf
		}
	}
	if ls, ok := scalarString(left); ok {
		if rs, ok := scalarString(right); ok {
			return ls == rs
		}
	}
	return reflect.DeepEqual(left, right)
}

func compareValues(left, right interface{}) (int, bool) {
	if lf, lok := numericValue(left); lok {
		if rf, rok := numericValue(right); rok {
			switch {
			case lf < rf:
				return -1, true
			case lf > rf:
				return 1, true
			default:
				return 0, true
			}
		}
	}
	if ls, ok := scalarString(left); ok {
		if rs, ok := scalarString(right); ok {
			return strings.Compare(ls, rs), true
		}
	}
	return 0, false
}

func numericValue(value interface{}) (float64, bool) {
	switch v := value.(type) {
	case int:
		return float64(v), true
	case int8:
		return float64(v), true
	case int16:
		return float64(v), true
	case int32:
		return float64(v), true
	case int64:
		return float64(v), true
	case uint:
		return float64(v), true
	case uint8:
		return float64(v), true
	case uint16:
		return float64(v), true
	case uint32:
		return float64(v), true
	case uint64:
		return float64(v), true
	case float32:
		return float64(v), true
	case float64:
		return v, true
	case json.Number:
		number, err := v.Float64()
		return number, err == nil
	case string:
		number, err := strconv.ParseFloat(strings.TrimSpace(v), 64)
		return number, err == nil
	default:
		return 0, false
	}
}

func scalarString(value interface{}) (string, bool) {
	switch v := value.(type) {
	case string:
		return v, true
	case NodeState:
		return string(v), true
	case json.Number:
		return v.String(), true
	case bool:
		return strconv.FormatBool(v), true
	case int, int8, int16, int32, int64, uint, uint8, uint16, uint32, uint64, float32, float64:
		return fmt.Sprint(v), true
	default:
		return "", false
	}
}

// acceptedDependencyStates reports which states of dep are explicitly
// accepted by an expression. Mentioned is false when the expression does not
// constrain dep at all. This is used to prevent a broad OR branch from
// silently masking a Failed or Omitted predecessor.
func acceptedDependencyStates(node exprNode, dep string) (map[NodeState]bool, bool) {
	allStates := func() map[NodeState]bool {
		return map[NodeState]bool{
			StatePending:   true,
			StateRunning:   true,
			StateSucceeded: true,
			StateFailed:    true,
			StateSkipped:   true,
			StateOmitted:   true,
		}
	}
	complement := func(states map[NodeState]bool) map[NodeState]bool {
		out := allStates()
		for state := range states {
			delete(out, state)
		}
		return out
	}

	switch value := node.(type) {
	case pathExpr:
		if state, ok := dependencyStateFromPath(value.path, dep); ok {
			return map[NodeState]bool{state: true}, true
		}
		return nil, false
	case literalExpr:
		return nil, false
	case unaryExpr:
		states, mentioned := acceptedDependencyStates(value.child, dep)
		if !mentioned {
			return nil, false
		}
		return complement(states), true
	case binaryExpr:
		left, leftMentioned := acceptedDependencyStates(value.left, dep)
		right, rightMentioned := acceptedDependencyStates(value.right, dep)
		switch value.op {
		case tokenOr:
			if !leftMentioned && !rightMentioned {
				return nil, false
			}
			out := make(map[NodeState]bool)
			for state := range left {
				out[state] = true
			}
			for state := range right {
				out[state] = true
			}
			return out, true
		case tokenAnd:
			if !leftMentioned && !rightMentioned {
				return nil, false
			}
			if !leftMentioned {
				return right, true
			}
			if !rightMentioned {
				return left, true
			}
			out := make(map[NodeState]bool)
			for state := range left {
				if right[state] {
					out[state] = true
				}
			}
			return out, true
		}

		if value.op == tokenEQ || value.op == tokenNEQ {
			if _, ok := dependencyIdentityPath(value.left, dep); ok {
				if state, ok := expressionStateLiteral(value.right); ok {
					set := map[NodeState]bool{state: true}
					if value.op == tokenNEQ {
						set = complement(set)
					}
					return set, true
				}
				if literal, ok := expressionBoolLiteral(value.right); ok {
					states, mentioned := acceptedDependencyStates(value.left, dep)
					if !mentioned {
						states = allStates()
					}
					if (value.op == tokenEQ && !literal) || (value.op == tokenNEQ && literal) {
						states = complement(states)
					}
					return states, true
				}
			}
			if _, ok := dependencyIdentityPath(value.right, dep); ok {
				if state, ok := expressionStateLiteral(value.left); ok {
					set := map[NodeState]bool{state: true}
					if value.op == tokenNEQ {
						set = complement(set)
					}
					return set, true
				}
				if literal, ok := expressionBoolLiteral(value.left); ok {
					states, mentioned := acceptedDependencyStates(value.right, dep)
					if !mentioned {
						states = allStates()
					}
					if (value.op == tokenEQ && !literal) || (value.op == tokenNEQ && literal) {
						states = complement(states)
					}
					return states, true
				}
			}
			if statePath, ok := dependencyStatePath(value.left, dep); ok {
				if literal, ok := expressionBoolLiteral(value.right); ok {
					set := map[NodeState]bool{statePath: true}
					if (value.op == tokenEQ && !literal) || (value.op == tokenNEQ && literal) {
						set = complement(set)
					}
					return set, true
				}
			}
			if statePath, ok := dependencyStatePath(value.right, dep); ok {
				if literal, ok := expressionBoolLiteral(value.left); ok {
					set := map[NodeState]bool{statePath: true}
					if (value.op == tokenEQ && !literal) || (value.op == tokenNEQ && literal) {
						set = complement(set)
					}
					return set, true
				}
			}
		}
	}
	return nil, false
}

func dependencyStateFromPath(path, dep string) (NodeState, bool) {
	segments, err := splitExpressionPath(path)
	if err != nil || len(segments) == 0 {
		return "", false
	}
	if segments[0] == "tasks" || segments[0] == "steps" {
		if len(segments) < 2 {
			return "", false
		}
		segments = segments[1:]
	}
	if len(segments) != 2 || segments[0] != dep {
		return "", false
	}
	return parseStateName(segments[1])
}

func dependencyIdentityPath(expression exprNode, dep string) (string, bool) {
	path, ok := expression.(pathExpr)
	if !ok {
		return "", false
	}
	segments, err := splitExpressionPath(path.path)
	if err != nil || len(segments) == 0 {
		return "", false
	}
	if segments[0] == "tasks" || segments[0] == "steps" {
		if len(segments) < 2 {
			return "", false
		}
		segments = segments[1:]
	}
	return path.path, len(segments) == 1 && segments[0] == dep
}

func dependencyStatePath(expression exprNode, dep string) (NodeState, bool) {
	path, ok := expression.(pathExpr)
	if !ok {
		return "", false
	}
	return dependencyStateFromPath(path.path, dep)
}

func expressionStateLiteral(expression exprNode) (NodeState, bool) {
	switch value := expression.(type) {
	case literalExpr:
		text, ok := value.value.(string)
		if !ok {
			return "", false
		}
		return parseStateName(text)
	case pathExpr:
		segments, err := splitExpressionPath(value.path)
		if err != nil || len(segments) != 1 {
			return "", false
		}
		return parseStateName(segments[0])
	default:
		return "", false
	}
}

func expressionBoolLiteral(expression exprNode) (bool, bool) {
	value, ok := expression.(literalExpr)
	if !ok {
		return false, false
	}
	boolValue, ok := value.value.(bool)
	return boolValue, ok
}
