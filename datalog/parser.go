package datalog

import (
	"fmt"
	"strconv"
	"strings"
	"unicode"
)

type tokenKind int

const (
	tkIdent tokenKind = iota
	tkString
	tkNumber
	tkPunct
	tkEOF
)

type token struct {
	kind tokenKind
	text string
	line int
	col  int
}

type lexer struct {
	src    string
	pos    int
	line   int
	col    int
	tokens []token
}

func lex(src string) ([]token, error) {
	l := &lexer{src: src, line: 1, col: 1}
	for l.pos < len(l.src) {
		r := rune(l.src[l.pos])
		switch {
		case r == '\n':
			l.pos++
			l.line++
			l.col = 1
		case unicode.IsSpace(r):
			l.advance()
		case r == '%':
			for l.pos < len(l.src) && l.src[l.pos] != '\n' {
				l.advance()
			}
		case r == '"':
			if err := l.lexString(); err != nil {
				return nil, err
			}
		case r == '(' || r == ')' || r == ',' || r == '.':
			l.emitPunct(string(r))
		case r == ':':
			if l.pos+1 >= len(l.src) || l.src[l.pos+1] != '-' {
				return nil, fmt.Errorf("expected :- at line %d col %d", l.line, l.col)
			}
			l.emitPunct(":-")
		case r == '!':
			if l.pos+1 < len(l.src) && l.src[l.pos+1] == '=' {
				l.emitPunct("!=")
			} else {
				l.emitPunct("!")
			}
		case r == '=':
			l.emitPunct("=")
		case r == '<' || r == '>':
			l.lexCompare(r)
		case r == '-' || (r >= '0' && r <= '9'):
			if err := l.lexNumber(); err != nil {
				return nil, err
			}
		case isIdentStart(r):
			l.lexIdent()
		default:
			return nil, fmt.Errorf("unexpected character %q at line %d col %d", r, l.line, l.col)
		}
	}
	l.tokens = append(l.tokens, token{kind: tkEOF, line: l.line, col: l.col})
	return l.tokens, nil
}

func (l *lexer) advance() rune {
	r := rune(l.src[l.pos])
	l.pos++
	l.col++
	return r
}

func (l *lexer) emitPunct(text string) {
	l.tokens = append(l.tokens, token{kind: tkPunct, text: text, line: l.line, col: l.col})
	for range text {
		l.advance()
	}
}

func (l *lexer) lexString() error {
	startLine, startCol := l.line, l.col
	l.advance()
	var b strings.Builder
	for l.pos < len(l.src) && l.src[l.pos] != '"' {
		if l.src[l.pos] == '\\' && l.pos+1 < len(l.src) {
			esc := l.src[l.pos+1]
			l.advance()
			switch esc {
			case 'n':
				b.WriteByte('\n')
			case 't':
				b.WriteByte('\t')
			case '"':
				b.WriteByte('"')
			case '\\':
				b.WriteByte('\\')
			default:
				return fmt.Errorf("invalid escape \\%c at line %d", esc, l.line)
			}
			l.advance()
			continue
		}
		b.WriteByte(l.src[l.pos])
		l.advance()
	}
	if l.pos >= len(l.src) {
		return fmt.Errorf("unterminated string at line %d col %d", startLine, startCol)
	}
	l.advance()
	l.tokens = append(l.tokens, token{kind: tkString, text: b.String(), line: startLine, col: startCol})
	return nil
}

func (l *lexer) lexCompare(first rune) {
	text := string(first)
	if l.pos+1 < len(l.src) && l.src[l.pos+1] == '=' {
		text += "="
	}
	l.emitPunct(text)
}

func (l *lexer) lexNumber() error {
	startLine, startCol := l.line, l.col
	start := l.pos
	if l.src[l.pos] == '-' {
		l.advance()
	}
	hasDigit := false
	for l.pos < len(l.src) && l.src[l.pos] >= '0' && l.src[l.pos] <= '9' {
		hasDigit = true
		l.advance()
	}
	if l.pos < len(l.src) && l.src[l.pos] == '.' &&
		l.pos+1 < len(l.src) && l.src[l.pos+1] >= '0' && l.src[l.pos+1] <= '9' {
		l.advance()
		for l.pos < len(l.src) && l.src[l.pos] >= '0' && l.src[l.pos] <= '9' {
			hasDigit = true
			l.advance()
		}
	}
	if !hasDigit {
		return fmt.Errorf("malformed number at line %d col %d", startLine, startCol)
	}
	l.tokens = append(l.tokens, token{kind: tkNumber, text: l.src[start:l.pos], line: startLine, col: startCol})
	return nil
}

func (l *lexer) lexIdent() {
	startLine, startCol := l.line, l.col
	start := l.pos
	for l.pos < len(l.src) && isIdentPart(rune(l.src[l.pos])) {
		l.advance()
	}
	l.tokens = append(l.tokens, token{kind: tkIdent, text: l.src[start:l.pos], line: startLine, col: startCol})
}

func isIdentStart(r rune) bool {
	return r == '_' || unicode.IsLetter(r)
}

func isIdentPart(r rune) bool {
	return r == '_' || unicode.IsLetter(r) || unicode.IsDigit(r)
}

type parser struct {
	tokens []token
	pos    int
	anon   int
}

// ParseProgram parses Datalog text. Facts are written as atom(). and rules as
// head :- lit, ..., constraint. Negation uses the ! prefix; operators are
// =, !=, <, <=, > and >=. Upper-case identifiers are variables.
func ParseProgram(src string) (*Program, error) {
	tokens, err := lex(src)
	if err != nil {
		return nil, err
	}
	p := &parser{tokens: tokens}
	var rules []Rule
	for p.peek().kind != tkEOF {
		rule, err := p.parseRule()
		if err != nil {
			return nil, err
		}
		rules = append(rules, rule)
	}
	return &Program{Rules: rules}, nil
}

func (p *parser) peek() token { return p.tokens[p.pos] }

func (p *parser) next() token {
	t := p.tokens[p.pos]
	p.pos++
	return t
}

func (p *parser) expectPunct(text string) error {
	t := p.next()
	if t.kind != tkPunct || t.text != text {
		return fmt.Errorf("expected %q at line %d col %d, got %q", text, t.line, t.col, t.text)
	}
	return nil
}

func (p *parser) parseRule() (Rule, error) {
	head, err := p.parseAtom()
	if err != nil {
		return Rule{}, err
	}
	rule := Rule{Head: head}
	if p.peek().kind == tkPunct && p.peek().text == "." {
		p.next()
		return rule, nil
	}
	if err := p.expectPunct(":-"); err != nil {
		return Rule{}, err
	}
	for {
		if con, ok, err := p.tryParseConstraint(); err != nil {
			return Rule{}, err
		} else if ok {
			rule.Constraints = append(rule.Constraints, con)
		} else {
			negated := false
			if p.peek().kind == tkPunct && p.peek().text == "!" {
				p.next()
				negated = true
			}
			atom, err := p.parseAtom()
			if err != nil {
				return Rule{}, err
			}
			rule.Body = append(rule.Body, Literal{Atom: atom, Negated: negated})
		}
		t := p.next()
		if t.kind == tkPunct && t.text == "." {
			break
		}
		if t.kind != tkPunct || t.text != "," {
			return Rule{}, fmt.Errorf("expected ',' or '.' at line %d col %d, got %q", t.line, t.col, t.text)
		}
	}
	return rule, nil
}

func (p *parser) tryParseConstraint() (Constraint, bool, error) {
	t := p.peek()
	if t.kind != tkIdent && t.kind != tkNumber && t.kind != tkString {
		return Constraint{}, false, nil
	}
	if p.pos+1 >= len(p.tokens) {
		return Constraint{}, false, nil
	}
	next := p.tokens[p.pos+1]
	if next.kind != tkPunct || !isCompareOp(next.text) {
		return Constraint{}, false, nil
	}
	con, err := p.parseConstraint()
	return con, err == nil, err
}

func isCompareOp(text string) bool {
	switch text {
	case "=", "!=", "<", "<=", ">", ">=":
		return true
	default:
		return false
	}
}

func (p *parser) parseConstraint() (Constraint, error) {
	left, err := p.parseTerm()
	if err != nil {
		return Constraint{}, err
	}
	opTok := p.next()
	if opTok.kind != tkPunct || !isCompareOp(opTok.text) {
		return Constraint{}, fmt.Errorf("expected comparison operator at line %d col %d", opTok.line, opTok.col)
	}
	right, err := p.parseTerm()
	if err != nil {
		return Constraint{}, err
	}
	return Constraint{Left: left, Op: parseOp(opTok.text), Right: right}, nil
}

func parseOp(text string) Op {
	switch text {
	case "=":
		return OpEq
	case "!=":
		return OpNe
	case "<":
		return OpLt
	case "<=":
		return OpLe
	case ">":
		return OpGt
	default:
		return OpGe
	}
}

func (p *parser) parseAtom() (Atom, error) {
	nameTok := p.next()
	if nameTok.kind != tkIdent {
		return Atom{}, fmt.Errorf("expected predicate name at line %d col %d, got %q", nameTok.line, nameTok.col, nameTok.text)
	}
	if err := p.expectPunct("("); err != nil {
		return Atom{}, err
	}
	var args []Term
	for {
		term, err := p.parseTerm()
		if err != nil {
			return Atom{}, err
		}
		args = append(args, term)
		t := p.next()
		if t.kind == tkPunct && t.text == ")" {
			break
		}
		if t.kind != tkPunct || t.text != "," {
			return Atom{}, fmt.Errorf("expected ',' or ')' at line %d col %d, got %q", t.line, t.col, t.text)
		}
	}
	return Atom{Pred: nameTok.text, Args: args}, nil
}

func (p *parser) parseTerm() (Term, error) {
	t := p.next()
	switch t.kind {
	case tkString:
		return C(t.text), nil
	case tkNumber:
		if strings.Contains(t.text, ".") {
			f, err := strconv.ParseFloat(t.text, 64)
			if err != nil {
				return nil, fmt.Errorf("bad number %q at line %d", t.text, t.line)
			}
			return C(f), nil
		}
		n, err := strconv.Atoi(t.text)
		if err != nil {
			return nil, fmt.Errorf("bad number %q at line %d", t.text, t.line)
		}
		return C(n), nil
	case tkIdent:
		if t.text == "_" {
			p.anon++
			return V(fmt.Sprintf("_anon%d", p.anon)), nil
		}
		r := rune(t.text[0])
		if unicode.IsUpper(r) || r == '_' {
			return V(t.text), nil
		}
		return C(t.text), nil
	default:
		return nil, fmt.Errorf("expected term at line %d col %d, got %q", t.line, t.col, t.text)
	}
}
