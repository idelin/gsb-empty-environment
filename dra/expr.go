package dra

import (
	"fmt"
	"strconv"
	"strings"
)

// Expression is a compiled boolean selector expression.
//
// The expression language is intentionally small and dependency-free:
//
//	attr                     device attribute (or device capacity fallback)
//	capacity.memory          qualified capacity value
//	attributes["a/b"]        bracket form for arbitrary attribute names
//	100, "A100", true        literals
//	1 + 2 * 3                integer arithmetic
//	a && b || !c             logical operators (&&, ||, !)
//	driverVersion >= semver("550.0.0")
//	model in ["A100", "H100"]
//
// Bare identifiers may contain letters, digits, underscores, and dots. Device
// attribute names containing slashes, hyphens, or other characters should use
// the bracket form.
type Expression struct {
	source string
	root   exprNode
}

// CompileExpression parses a selector expression.
func CompileExpression(source string) (*Expression, error) {
	toks, err := lexExpression(source)
	if err != nil {
		return nil, err
	}
	p := &exprParser{tokens: toks, source: source}
	root, err := p.parseOr()
	if err != nil {
		return nil, err
	}
	if p.peek().kind != tokEOF {
		return nil, p.errf(p.peek().pos, "unexpected token %q", p.peek().text)
	}
	return &Expression{source: source, root: root}, nil
}

// Source returns the original expression text.
func (e *Expression) Source() string { return e.source }

// Eval evaluates the expression against a device's attributes and capacity.
// A missing attribute, a type error, or a non-boolean result is returned as an
// error. Selectors that should tolerate missing attributes can use has(...).
func (e *Expression) Eval(attrs map[string]Attribute, capacity map[string]int64) (bool, error) {
	if e == nil || e.root == nil {
		return false, fmt.Errorf("%w: nil expression", ErrExpression)
	}
	v, err := e.root.eval(&evalContext{attrs: attrs, capacity: capacity})
	if err != nil {
		return false, err
	}
	if v.kind != valBool {
		return false, fmt.Errorf("%w: expression %q produced %s, want bool", ErrExpression, e.source, v.kind)
	}
	return v.b, nil
}

// EvalDevice evaluates the expression against d.
func (e *Expression) EvalDevice(d *Device) (bool, error) {
	if d == nil {
		return false, fmt.Errorf("%w: nil device", ErrExpression)
	}
	return e.Eval(d.Attributes, d.Capacity)
}

// EvalSelector compiles and evaluates a selector in one call.
func EvalSelector(source string, attrs map[string]Attribute, capacity map[string]int64) (bool, error) {
	expr, err := CompileExpression(source)
	if err != nil {
		return false, err
	}
	return expr.Eval(attrs, capacity)
}

// -----------------------------------------------------------------------------
// Values

type valueKind uint8

const (
	valBool valueKind = iota + 1
	valInt
	valString
	valSemver
	valList
)

func (k valueKind) String() string {
	switch k {
	case valBool:
		return "bool"
	case valInt:
		return "int"
	case valString:
		return "string"
	case valSemver:
		return "semver"
	case valList:
		return "list"
	default:
		return "invalid"
	}
}

type value struct {
	kind valueKind
	b    bool
	i    int64
	s    string
	ver  Version
	list []value
}

func boolValue(v bool) value     { return value{kind: valBool, b: v} }
func intValue(v int64) value     { return value{kind: valInt, i: v} }
func stringValue(v string) value { return value{kind: valString, s: v} }
func semverValue(v Version) value {
	return value{kind: valSemver, ver: v}
}
func listValue(v []value) value { return value{kind: valList, list: v} }

func (v value) key() string {
	switch v.kind {
	case valBool:
		if v.b {
			return "b:1"
		}
		return "b:0"
	case valInt:
		return "i:" + strconv.FormatInt(v.i, 10)
	case valString:
		return "s:" + strconv.Quote(v.s)
	case valSemver:
		// Build metadata does not participate in semantic-version equality.
		s := fmt.Sprintf("%d.%d.%d", v.ver.Major, v.ver.Minor, v.ver.Patch)
		if v.ver.Prerelease != "" {
			s += "-" + v.ver.Prerelease
		}
		return "v:" + s
	case valList:
		var b strings.Builder
		b.WriteString("l:[")
		for i, item := range v.list {
			if i > 0 {
				b.WriteByte(',')
			}
			b.WriteString(item.key())
		}
		b.WriteByte(']')
		return b.String()
	default:
		return "?"
	}
}

func attributeValue(a Attribute) (value, error) {
	switch a.Kind {
	case KindString:
		return stringValue(a.String), nil
	case KindInt:
		return intValue(a.Int), nil
	case KindBool:
		return boolValue(a.Bool), nil
	case KindSemver:
		v, err := ParseSemver(a.String)
		if err != nil {
			return value{}, fmt.Errorf("%w: %v", ErrExpression, err)
		}
		return semverValue(v), nil
	default:
		return value{}, fmt.Errorf("%w: unknown attribute kind %q", ErrExpression, a.Kind)
	}
}

type evalContext struct {
	attrs    map[string]Attribute
	capacity map[string]int64
}

func (c *evalContext) lookup(name string) (value, error) {
	v, ok, err := lookupValue(c.attrs, c.capacity, name)
	if err != nil {
		return value{}, err
	}
	if !ok {
		return value{}, fmt.Errorf("%w: attribute %q is not present", ErrExpression, name)
	}
	return v, nil
}

// lookupValue resolves a name against exact attributes, exact capacity values,
// and the attributes./attr./capacity./device.attributes./device.capacity.
// namespaces, in that order.
func lookupValue(attrs map[string]Attribute, capacity map[string]int64, name string) (value, bool, error) {
	if a, ok := attrs[name]; ok {
		v, err := attributeValue(a)
		return v, err == nil, err
	}
	if n, ok := capacity[name]; ok {
		return intValue(n), true, nil
	}
	if key, ok := trimPrefix(name, "device.attributes.", "device.attr.", "attributes.", "attr."); ok {
		if a, found := attrs[key]; found {
			v, err := attributeValue(a)
			return v, err == nil, err
		}
		return value{}, false, nil
	}
	if key, ok := trimPrefix(name, "device.capacity.", "capacity."); ok {
		if n, found := capacity[key]; found {
			return intValue(n), true, nil
		}
		return value{}, false, nil
	}
	return value{}, false, nil
}

func trimPrefix(s string, prefixes ...string) (string, bool) {
	for _, p := range prefixes {
		if strings.HasPrefix(s, p) {
			return s[len(p):], true
		}
	}
	return "", false
}

func existsValue(attrs map[string]Attribute, capacity map[string]int64, name string) bool {
	_, ok, _ := lookupValue(attrs, capacity, name)
	return ok
}

// -----------------------------------------------------------------------------
// Lexer

type tokenKind uint8

const (
	tokEOF tokenKind = iota
	tokIdent
	tokInt
	tokString
	tokLParen
	tokRParen
	tokLBracket
	tokRBracket
	tokComma
	tokPlus
	tokMinus
	tokStar
	tokSlash
	tokPercent
	tokEq
	tokNe
	tokLt
	tokLe
	tokGt
	tokGe
	tokAnd
	tokOr
	tokNot
	tokIn
)

type token struct {
	kind tokenKind
	text string
	pos  int
}

func (t token) String() string {
	if t.kind == tokEOF {
		return "end of expression"
	}
	return strconv.Quote(t.text)
}

func lexExpression(src string) ([]token, error) {
	var toks []token
	for i := 0; i < len(src); {
		c := src[i]
		if isSpace(c) {
			i++
			continue
		}
		start := i
		switch {
		case isIdentStart(c):
			i++
			for i < len(src) && isIdentPart(src[i]) {
				i++
			}
			word := src[start:i]
			kind := tokIdent
			switch word {
			case "true", "false":
				kind = tokIdent // boolean literal, recognized by the parser
			case "in":
				kind = tokIn
			case "not":
				kind = tokNot
			}
			toks = append(toks, token{kind: kind, text: word, pos: start})
		case c >= '0' && c <= '9':
			i++
			for i < len(src) && src[i] >= '0' && src[i] <= '9' {
				i++
			}
			toks = append(toks, token{kind: tokInt, text: src[start:i], pos: start})
		case c == '"' || c == '\'':
			s, next, err := lexString(src, i)
			if err != nil {
				return nil, err
			}
			toks = append(toks, token{kind: tokString, text: s, pos: start})
			i = next
		case c == '(':
			toks = append(toks, token{kind: tokLParen, text: "(", pos: start})
			i++
		case c == ')':
			toks = append(toks, token{kind: tokRParen, text: ")", pos: start})
			i++
		case c == '[':
			toks = append(toks, token{kind: tokLBracket, text: "[", pos: start})
			i++
		case c == ']':
			toks = append(toks, token{kind: tokRBracket, text: "]", pos: start})
			i++
		case c == ',':
			toks = append(toks, token{kind: tokComma, text: ",", pos: start})
			i++
		case c == '+':
			toks = append(toks, token{kind: tokPlus, text: "+", pos: start})
			i++
		case c == '-':
			toks = append(toks, token{kind: tokMinus, text: "-", pos: start})
			i++
		case c == '*':
			toks = append(toks, token{kind: tokStar, text: "*", pos: start})
			i++
		case c == '/':
			toks = append(toks, token{kind: tokSlash, text: "/", pos: start})
			i++
		case c == '%':
			toks = append(toks, token{kind: tokPercent, text: "%", pos: start})
			i++
		case c == '=':
			if i+1 < len(src) && src[i+1] == '=' {
				toks = append(toks, token{kind: tokEq, text: "==", pos: start})
				i += 2
			} else {
				return nil, fmt.Errorf("%w: position %d: use == for equality", ErrExpression, start)
			}
		case c == '!':
			if i+1 < len(src) && src[i+1] == '=' {
				toks = append(toks, token{kind: tokNe, text: "!=", pos: start})
				i += 2
			} else {
				toks = append(toks, token{kind: tokNot, text: "!", pos: start})
				i++
			}
		case c == '<':
			if i+1 < len(src) && src[i+1] == '=' {
				toks = append(toks, token{kind: tokLe, text: "<=", pos: start})
				i += 2
			} else {
				toks = append(toks, token{kind: tokLt, text: "<", pos: start})
				i++
			}
		case c == '>':
			if i+1 < len(src) && src[i+1] == '=' {
				toks = append(toks, token{kind: tokGe, text: ">=", pos: start})
				i += 2
			} else {
				toks = append(toks, token{kind: tokGt, text: ">", pos: start})
				i++
			}
		case c == '&':
			if i+1 < len(src) && src[i+1] == '&' {
				toks = append(toks, token{kind: tokAnd, text: "&&", pos: start})
				i += 2
			} else {
				return nil, fmt.Errorf("%w: position %d: use && for logical and", ErrExpression, start)
			}
		case c == '|':
			if i+1 < len(src) && src[i+1] == '|' {
				toks = append(toks, token{kind: tokOr, text: "||", pos: start})
				i += 2
			} else {
				return nil, fmt.Errorf("%w: position %d: use || for logical or", ErrExpression, start)
			}
		default:
			return nil, fmt.Errorf("%w: position %d: unexpected character %q", ErrExpression, start, c)
		}
	}
	return append(toks, token{kind: tokEOF, pos: len(src)}), nil
}

func lexString(src string, start int) (string, int, error) {
	quote := src[start]
	var b strings.Builder
	for i := start + 1; i < len(src); i++ {
		c := src[i]
		if c == quote {
			return b.String(), i + 1, nil
		}
		if c != '\\' {
			b.WriteByte(c)
			continue
		}
		if i+1 >= len(src) {
			return "", 0, fmt.Errorf("%w: position %d: unterminated escape", ErrExpression, start)
		}
		i++
		switch src[i] {
		case 'n':
			b.WriteByte('\n')
		case 'r':
			b.WriteByte('\r')
		case 't':
			b.WriteByte('\t')
		case '\\':
			b.WriteByte('\\')
		case '"':
			b.WriteByte('"')
		case '\'':
			b.WriteByte('\'')
		case '0':
			b.WriteByte(0)
		default:
			return "", 0, fmt.Errorf("%w: position %d: unsupported escape \\%c", ErrExpression, i-1, src[i])
		}
	}
	return "", 0, fmt.Errorf("%w: position %d: unterminated string literal", ErrExpression, start)
}

func isSpace(c byte) bool {
	return c == ' ' || c == '\t' || c == '\n' || c == '\r'
}

func isIdentStart(c byte) bool {
	return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
}

func isIdentPart(c byte) bool {
	return isIdentStart(c) || (c >= '0' && c <= '9') || c == '.'
}

// -----------------------------------------------------------------------------
// Parser

type exprParser struct {
	tokens []token
	pos    int
	source string
}

func (p *exprParser) peek() token {
	if p.pos >= len(p.tokens) {
		return token{kind: tokEOF, pos: len(p.source)}
	}
	return p.tokens[p.pos]
}

func (p *exprParser) peekN(n int) token {
	if p.pos+n >= len(p.tokens) {
		return token{kind: tokEOF, pos: len(p.source)}
	}
	return p.tokens[p.pos+n]
}

func (p *exprParser) next() token {
	t := p.peek()
	if p.pos < len(p.tokens) {
		p.pos++
	}
	return t
}

func (p *exprParser) accept(kind tokenKind) (token, bool) {
	if p.peek().kind == kind {
		return p.next(), true
	}
	return token{}, false
}

func (p *exprParser) expect(kind tokenKind, what string) (token, error) {
	t := p.peek()
	if t.kind != kind {
		return token{}, p.errf(t.pos, "expected %s, got %s", what, t)
	}
	return p.next(), nil
}

func (p *exprParser) errf(pos int, format string, args ...any) error {
	return fmt.Errorf("%w: position %d: %s", ErrExpression, pos, fmt.Sprintf(format, args...))
}

func (p *exprParser) parseOr() (exprNode, error) {
	left, err := p.parseAnd()
	if err != nil {
		return nil, err
	}
	for {
		if _, ok := p.accept(tokOr); !ok {
			return left, nil
		}
		right, err := p.parseAnd()
		if err != nil {
			return nil, err
		}
		left = &binaryNode{op: opOr, left: left, right: right}
	}
}

func (p *exprParser) parseAnd() (exprNode, error) {
	left, err := p.parseComparison()
	if err != nil {
		return nil, err
	}
	for {
		if _, ok := p.accept(tokAnd); !ok {
			return left, nil
		}
		right, err := p.parseComparison()
		if err != nil {
			return nil, err
		}
		left = &binaryNode{op: opAnd, left: left, right: right}
	}
}

func (p *exprParser) parseComparison() (exprNode, error) {
	left, err := p.parseAdditive()
	if err != nil {
		return nil, err
	}
	for {
		var op binaryOp
		switch p.peek().kind {
		case tokEq:
			op = opEq
		case tokNe:
			op = opNe
		case tokLt:
			op = opLt
		case tokLe:
			op = opLe
		case tokGt:
			op = opGt
		case tokGe:
			op = opGe
		case tokIn:
			op = opIn
		case tokNot:
			if p.peekN(1).kind != tokIn {
				return left, nil
			}
			p.next()
			p.next()
			right, err := p.parseAdditive()
			if err != nil {
				return nil, err
			}
			left = &binaryNode{op: opNotIn, left: left, right: right}
			continue
		default:
			return left, nil
		}
		p.next()
		right, err := p.parseAdditive()
		if err != nil {
			return nil, err
		}
		left = &binaryNode{op: op, left: left, right: right}
	}
}

func (p *exprParser) parseAdditive() (exprNode, error) {
	left, err := p.parseMultiplicative()
	if err != nil {
		return nil, err
	}
	for {
		var op binaryOp
		switch p.peek().kind {
		case tokPlus:
			op = opAdd
		case tokMinus:
			op = opSub
		default:
			return left, nil
		}
		p.next()
		right, err := p.parseMultiplicative()
		if err != nil {
			return nil, err
		}
		left = &binaryNode{op: op, left: left, right: right}
	}
}

func (p *exprParser) parseMultiplicative() (exprNode, error) {
	left, err := p.parseUnary()
	if err != nil {
		return nil, err
	}
	for {
		var op binaryOp
		switch p.peek().kind {
		case tokStar:
			op = opMul
		case tokSlash:
			op = opDiv
		case tokPercent:
			op = opMod
		default:
			return left, nil
		}
		p.next()
		right, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		left = &binaryNode{op: op, left: left, right: right}
	}
}

func (p *exprParser) parseUnary() (exprNode, error) {
	switch p.peek().kind {
	case tokNot:
		t := p.next()
		x, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		return &unaryNode{op: unaryNot, x: x, pos: t.pos}, nil
	case tokMinus:
		t := p.next()
		x, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		return &unaryNode{op: unaryNeg, x: x, pos: t.pos}, nil
	case tokPlus:
		p.next()
		return p.parseUnary()
	default:
		return p.parsePrimary()
	}
}

func (p *exprParser) parsePrimary() (exprNode, error) {
	t := p.peek()
	var node exprNode
	switch t.kind {
	case tokInt:
		p.next()
		n, err := strconv.ParseInt(t.text, 10, 64)
		if err != nil {
			return nil, p.errf(t.pos, "invalid integer %q: %v", t.text, err)
		}
		node = &literalNode{value: intValue(n), pos: t.pos}
	case tokString:
		p.next()
		node = &literalNode{value: stringValue(t.text), pos: t.pos}
	case tokIdent:
		p.next()
		switch t.text {
		case "true":
			node = &literalNode{value: boolValue(true), pos: t.pos}
		case "false":
			node = &literalNode{value: boolValue(false), pos: t.pos}
		default:
			if p.peek().kind == tokLParen {
				call, err := p.parseCall(t)
				if err != nil {
					return nil, err
				}
				node = call
			} else {
				node = &identNode{name: t.text, pos: t.pos}
			}
		}
	case tokLParen:
		p.next()
		inner, err := p.parseOr()
		if err != nil {
			return nil, err
		}
		if _, err := p.expect(tokRParen, ")"); err != nil {
			return nil, err
		}
		node = inner
	case tokLBracket:
		p.next()
		var items []exprNode
		if p.peek().kind != tokRBracket {
			for {
				item, err := p.parseOr()
				if err != nil {
					return nil, err
				}
				items = append(items, item)
				if _, ok := p.accept(tokComma); !ok {
					break
				}
			}
		}
		if _, err := p.expect(tokRBracket, "]"); err != nil {
			return nil, err
		}
		node = &listNode{items: items, pos: t.pos}
	default:
		return nil, p.errf(t.pos, "unexpected token %s", t)
	}

	for p.peek().kind == tokLBracket {
		open := p.next()
		key, err := p.parseOr()
		if err != nil {
			return nil, err
		}
		if _, err := p.expect(tokRBracket, "]"); err != nil {
			return nil, err
		}
		node = &indexNode{base: node, key: key, pos: open.pos}
	}
	return node, nil
}

func (p *exprParser) parseCall(name token) (exprNode, error) {
	if _, err := p.expect(tokLParen, "("); err != nil {
		return nil, err
	}
	var args []exprNode
	if p.peek().kind != tokRParen {
		for {
			arg, err := p.parseOr()
			if err != nil {
				return nil, err
			}
			args = append(args, arg)
			if _, ok := p.accept(tokComma); !ok {
				break
			}
		}
	}
	if _, err := p.expect(tokRParen, ")"); err != nil {
		return nil, err
	}
	switch name.text {
	case "semver":
		if len(args) != 1 {
			return nil, p.errf(name.pos, "semver() expects one argument")
		}
		if lit, ok := args[0].(*literalNode); ok && lit.value.kind == valString {
			if _, err := ParseSemver(lit.value.s); err != nil {
				return nil, p.errf(name.pos, "invalid semver literal: %v", err)
			}
		}
	case "has":
		if len(args) != 1 {
			return nil, p.errf(name.pos, "has() expects one argument")
		}
	case "int":
		if len(args) != 1 {
			return nil, p.errf(name.pos, "int() expects one argument")
		}
		if lit, ok := args[0].(*literalNode); ok && lit.value.kind == valString {
			if _, err := strconv.ParseInt(strings.TrimSpace(lit.value.s), 10, 64); err != nil {
				return nil, p.errf(name.pos, "invalid int literal: %q", lit.value.s)
			}
		}
	case "string":
		if len(args) != 1 {
			return nil, p.errf(name.pos, "string() expects one argument")
		}
	default:
		return nil, p.errf(name.pos, "unknown function %q", name.text)
	}
	return &callNode{name: name.text, args: args, pos: name.pos}, nil
}

// -----------------------------------------------------------------------------
// Evaluator

type exprNode interface {
	eval(*evalContext) (value, error)
}

type literalNode struct {
	value value
	pos   int
}

func (n *literalNode) eval(*evalContext) (value, error) { return n.value, nil }

type identNode struct {
	name string
	pos  int
}

func (n *identNode) eval(c *evalContext) (value, error) {
	v, err := c.lookup(n.name)
	if err != nil {
		return value{}, fmt.Errorf("%w: position %d: %v", ErrExpression, n.pos, err)
	}
	return v, nil
}

type listNode struct {
	items []exprNode
	pos   int
}

func (n *listNode) eval(c *evalContext) (value, error) {
	items := make([]value, 0, len(n.items))
	for _, item := range n.items {
		v, err := item.eval(c)
		if err != nil {
			return value{}, err
		}
		items = append(items, v)
	}
	return listValue(items), nil
}

type unaryOp uint8

const (
	unaryNot unaryOp = iota + 1
	unaryNeg
)

type unaryNode struct {
	op  unaryOp
	x   exprNode
	pos int
}

func (n *unaryNode) eval(c *evalContext) (value, error) {
	v, err := n.x.eval(c)
	if err != nil {
		return value{}, err
	}
	switch n.op {
	case unaryNot:
		if v.kind != valBool {
			return value{}, fmt.Errorf("%w: position %d: ! requires bool, got %s", ErrExpression, n.pos, v.kind)
		}
		return boolValue(!v.b), nil
	case unaryNeg:
		if v.kind != valInt {
			return value{}, fmt.Errorf("%w: position %d: unary - requires int, got %s", ErrExpression, n.pos, v.kind)
		}
		return intValue(-v.i), nil
	default:
		return value{}, fmt.Errorf("%w: position %d: unknown unary operator", ErrExpression, n.pos)
	}
}

type binaryOp uint8

const (
	opOr binaryOp = iota + 1
	opAnd
	opEq
	opNe
	opLt
	opLe
	opGt
	opGe
	opIn
	opNotIn
	opAdd
	opSub
	opMul
	opDiv
	opMod
)

func (op binaryOp) String() string {
	switch op {
	case opOr:
		return "||"
	case opAnd:
		return "&&"
	case opEq:
		return "=="
	case opNe:
		return "!="
	case opLt:
		return "<"
	case opLe:
		return "<="
	case opGt:
		return ">"
	case opGe:
		return ">="
	case opIn:
		return "in"
	case opNotIn:
		return "not in"
	case opAdd:
		return "+"
	case opSub:
		return "-"
	case opMul:
		return "*"
	case opDiv:
		return "/"
	case opMod:
		return "%"
	default:
		return "?"
	}
}

type binaryNode struct {
	op    binaryOp
	left  exprNode
	right exprNode
}

func (n *binaryNode) eval(c *evalContext) (value, error) {
	if n.op == opAnd || n.op == opOr {
		left, err := n.left.eval(c)
		if err != nil {
			return value{}, err
		}
		if left.kind != valBool {
			return value{}, fmt.Errorf("%w: %s requires bool operands, got %s", ErrExpression, n.op, left.kind)
		}
		if n.op == opAnd && !left.b {
			return boolValue(false), nil
		}
		if n.op == opOr && left.b {
			return boolValue(true), nil
		}
		right, err := n.right.eval(c)
		if err != nil {
			return value{}, err
		}
		if right.kind != valBool {
			return value{}, fmt.Errorf("%w: %s requires bool operands, got %s", ErrExpression, n.op, right.kind)
		}
		return boolValue(right.b), nil
	}

	left, err := n.left.eval(c)
	if err != nil {
		return value{}, err
	}
	right, err := n.right.eval(c)
	if err != nil {
		return value{}, err
	}

	switch n.op {
	case opEq, opNe:
		eq, err := valuesEqual(left, right)
		if err != nil {
			return value{}, err
		}
		if n.op == opNe {
			eq = !eq
		}
		return boolValue(eq), nil
	case opLt, opLe, opGt, opGe:
		cmp, err := valuesCompare(left, right)
		if err != nil {
			return value{}, err
		}
		var ok bool
		switch n.op {
		case opLt:
			ok = cmp < 0
		case opLe:
			ok = cmp <= 0
		case opGt:
			ok = cmp > 0
		case opGe:
			ok = cmp >= 0
		}
		return boolValue(ok), nil
	case opIn, opNotIn:
		if right.kind != valList {
			return value{}, fmt.Errorf("%w: %s requires a list on the right, got %s", ErrExpression, n.op, right.kind)
		}
		found := false
		for _, item := range right.list {
			eq, err := valuesEqual(left, item)
			if err != nil {
				return value{}, err
			}
			if eq {
				found = true
				break
			}
		}
		if n.op == opNotIn {
			found = !found
		}
		return boolValue(found), nil
	case opAdd:
		if left.kind == valInt && right.kind == valInt {
			return intValue(left.i + right.i), nil
		}
		if left.kind == valString && right.kind == valString {
			return stringValue(left.s + right.s), nil
		}
		return value{}, fmt.Errorf("%w: + requires two ints or two strings, got %s and %s", ErrExpression, left.kind, right.kind)
	case opSub, opMul, opDiv, opMod:
		if left.kind != valInt || right.kind != valInt {
			return value{}, fmt.Errorf("%w: %s requires int operands, got %s and %s", ErrExpression, n.op, left.kind, right.kind)
		}
		switch n.op {
		case opSub:
			return intValue(left.i - right.i), nil
		case opMul:
			return intValue(left.i * right.i), nil
		case opDiv:
			if right.i == 0 {
				return value{}, fmt.Errorf("%w: division by zero", ErrExpression)
			}
			return intValue(left.i / right.i), nil
		default:
			if right.i == 0 {
				return value{}, fmt.Errorf("%w: modulo by zero", ErrExpression)
			}
			return intValue(left.i % right.i), nil
		}
	default:
		return value{}, fmt.Errorf("%w: unknown binary operator", ErrExpression)
	}
}

type callNode struct {
	name string
	args []exprNode
	pos  int
}

func (n *callNode) eval(c *evalContext) (value, error) {
	switch n.name {
	case "has":
		ok, err := n.argExists(c, n.args[0])
		if err != nil {
			return value{}, err
		}
		return boolValue(ok), nil
	case "semver":
		v, err := n.args[0].eval(c)
		if err != nil {
			return value{}, err
		}
		switch v.kind {
		case valSemver:
			return v, nil
		case valString:
			ver, err := ParseSemver(v.s)
			if err != nil {
				return value{}, fmt.Errorf("%w: position %d: %v", ErrExpression, n.pos, err)
			}
			return semverValue(ver), nil
		default:
			return value{}, fmt.Errorf("%w: position %d: semver() requires string, got %s", ErrExpression, n.pos, v.kind)
		}
	case "int":
		v, err := n.args[0].eval(c)
		if err != nil {
			return value{}, err
		}
		switch v.kind {
		case valInt:
			return v, nil
		case valString:
			i, err := strconv.ParseInt(strings.TrimSpace(v.s), 10, 64)
			if err != nil {
				return value{}, fmt.Errorf("%w: position %d: cannot convert %q to int", ErrExpression, n.pos, v.s)
			}
			return intValue(i), nil
		default:
			return value{}, fmt.Errorf("%w: position %d: int() requires int or string, got %s", ErrExpression, n.pos, v.kind)
		}
	case "string":
		v, err := n.args[0].eval(c)
		if err != nil {
			return value{}, err
		}
		switch v.kind {
		case valString:
			return v, nil
		case valInt:
			return stringValue(strconv.FormatInt(v.i, 10)), nil
		case valBool:
			return stringValue(strconv.FormatBool(v.b)), nil
		case valSemver:
			return stringValue(v.ver.String()), nil
		default:
			return value{}, fmt.Errorf("%w: position %d: string() cannot convert %s", ErrExpression, n.pos, v.kind)
		}
	default:
		return value{}, fmt.Errorf("%w: position %d: unknown function %q", ErrExpression, n.pos, n.name)
	}
}

func (n *callNode) argExists(c *evalContext, arg exprNode) (bool, error) {
	switch a := arg.(type) {
	case *literalNode:
		if a.value.kind == valString {
			return existsValue(c.attrs, c.capacity, a.value.s), nil
		}
	case *identNode:
		return existsValue(c.attrs, c.capacity, a.name), nil
	case *indexNode:
		namespace, key, ok, err := a.indexParts(c)
		if err != nil {
			return false, err
		}
		if !ok {
			return false, nil
		}
		switch namespace {
		case "attributes":
			_, found := c.attrs[key]
			return found, nil
		case "capacity":
			_, found := c.capacity[key]
			return found, nil
		}
	}
	return false, fmt.Errorf("%w: position %d: has() expects an attribute name or attribute lookup", ErrExpression, n.pos)
}

type indexNode struct {
	base exprNode
	key  exprNode
	pos  int
}

func (n *indexNode) eval(c *evalContext) (value, error) {
	if namespace, key, ok, err := n.indexParts(c); err != nil {
		return value{}, err
	} else if ok {
		switch namespace {
		case "attributes":
			if a, found := c.attrs[key]; found {
				v, err := attributeValue(a)
				if err != nil {
					return value{}, err
				}
				return v, nil
			}
			return value{}, fmt.Errorf("%w: position %d: attribute %q is not present", ErrExpression, n.pos, key)
		case "capacity":
			if v, found := c.capacity[key]; found {
				return intValue(v), nil
			}
			return value{}, fmt.Errorf("%w: position %d: capacity %q is not present", ErrExpression, n.pos, key)
		}
	}

	base, err := n.base.eval(c)
	if err != nil {
		return value{}, err
	}
	key, err := n.key.eval(c)
	if err != nil {
		return value{}, err
	}
	if base.kind == valList && key.kind == valInt {
		if key.i < 0 || key.i >= int64(len(base.list)) {
			return value{}, fmt.Errorf("%w: position %d: list index %d out of range", ErrExpression, n.pos, key.i)
		}
		return base.list[key.i], nil
	}
	return value{}, fmt.Errorf("%w: position %d: unsupported index operation", ErrExpression, n.pos)
}

func (n *indexNode) indexParts(c *evalContext) (namespace, key string, handled bool, err error) {
	ident, ok := n.base.(*identNode)
	if !ok {
		return "", "", false, nil
	}
	switch ident.name {
	case "attributes", "attr", "device.attributes", "device.attr":
		namespace = "attributes"
	case "capacity", "device.capacity":
		namespace = "capacity"
	default:
		return "", "", false, nil
	}
	kv, err := n.key.eval(c)
	if err != nil {
		return "", "", false, err
	}
	if kv.kind != valString {
		return "", "", false, fmt.Errorf("%w: position %d: %s index must be a string, got %s", ErrExpression, n.pos, ident.name, kv.kind)
	}
	return namespace, kv.s, true, nil
}

func valuesEqual(a, b value) (bool, error) {
	if a.kind == valSemver || b.kind == valSemver {
		av, err := asSemver(a)
		if err != nil {
			return false, nil
		}
		bv, err := asSemver(b)
		if err != nil {
			return false, nil
		}
		return av.Compare(bv) == 0, nil
	}
	if a.kind != b.kind {
		return false, nil
	}
	switch a.kind {
	case valBool:
		return a.b == b.b, nil
	case valInt:
		return a.i == b.i, nil
	case valString:
		return a.s == b.s, nil
	case valList:
		if len(a.list) != len(b.list) {
			return false, nil
		}
		for i := range a.list {
			eq, err := valuesEqual(a.list[i], b.list[i])
			if err != nil || !eq {
				return false, err
			}
		}
		return true, nil
	default:
		return false, nil
	}
}

func asSemver(v value) (Version, error) {
	switch v.kind {
	case valSemver:
		return v.ver, nil
	case valString:
		return ParseSemver(v.s)
	default:
		return Version{}, fmt.Errorf("%w: cannot compare %s as semver", ErrExpression, v.kind)
	}
}

func valuesCompare(a, b value) (int, error) {
	if a.kind == valSemver || b.kind == valSemver {
		av, err := asSemver(a)
		if err != nil {
			return 0, err
		}
		bv, err := asSemver(b)
		if err != nil {
			return 0, err
		}
		return av.Compare(bv), nil
	}
	if a.kind != b.kind {
		return 0, fmt.Errorf("%w: cannot compare %s with %s", ErrExpression, a.kind, b.kind)
	}
	switch a.kind {
	case valInt:
		switch {
		case a.i < b.i:
			return -1, nil
		case a.i > b.i:
			return 1, nil
		default:
			return 0, nil
		}
	case valString:
		return strings.Compare(a.s, b.s), nil
	default:
		return 0, fmt.Errorf("%w: %s values are not ordered", ErrExpression, a.kind)
	}
}
