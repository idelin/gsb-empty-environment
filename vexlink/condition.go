package vexlink

import (
	"fmt"
	"strings"
)

// ConditionActive evaluates a build-tag predicate against the tags of a
// candidate configuration. An empty predicate is always active.
//
// The grammar supports the conventional Go tag operators &&, || and ! with
// parentheses, for example: `linux && cgo`, `!race || amd64`. Unknown tags
// evaluate to false, so a condition referencing a tag the configuration does
// not carry is inactive rather than assumed true.
func ConditionActive(expr string, tags []string) (bool, error) {
	set := make(map[string]bool, len(tags))
	for _, tag := range tags {
		set[tag] = true
	}
	tokens, err := tokenize(expr)
	if err != nil {
		return false, err
	}
	if len(tokens) == 0 {
		return true, nil
	}
	p := &tagParser{tokens: tokens, tags: set}
	value, err := p.parseOr()
	if err != nil {
		return false, err
	}
	if p.pos != len(p.tokens) {
		return false, fmt.Errorf("unexpected token %q in condition %q", p.tokens[p.pos], expr)
	}
	return value, nil
}

type tagToken struct {
	kind string
	text string
}

func tokenize(expr string) ([]tagToken, error) {
	var tokens []tagToken
	for i := 0; i < len(expr); {
		c := expr[i]
		switch {
		case c == ' ' || c == '\t':
			i++
		case c == '(':
			tokens = append(tokens, tagToken{kind: "(", text: "("})
			i++
		case c == ')':
			tokens = append(tokens, tagToken{kind: ")", text: ")"})
			i++
		case strings.HasPrefix(expr[i:], "&&"):
			tokens = append(tokens, tagToken{kind: "&&", text: "&&"})
			i += 2
		case strings.HasPrefix(expr[i:], "||"):
			tokens = append(tokens, tagToken{kind: "||", text: "||"})
			i += 2
		case c == '!':
			tokens = append(tokens, tagToken{kind: "!", text: "!"})
			i++
		default:
			start := i
			for i < len(expr) {
				ch := expr[i]
				if ch == ' ' || ch == '\t' || ch == '(' || ch == ')' || ch == '!' ||
					strings.HasPrefix(expr[i:], "&&") || strings.HasPrefix(expr[i:], "||") {
					break
				}
				i++
			}
			if start == i {
				return nil, fmt.Errorf("cannot tokenize condition %q at offset %d", expr, i)
			}
			tokens = append(tokens, tagToken{kind: "tag", text: expr[start:i]})
		}
	}
	return tokens, nil
}

type tagParser struct {
	tokens []tagToken
	pos    int
	tags   map[string]bool
}

func (p *tagParser) parseOr() (bool, error) {
	value, err := p.parseAnd()
	if err != nil {
		return false, err
	}
	for p.peek() == "||" {
		p.pos++
		rhs, err := p.parseAnd()
		if err != nil {
			return false, err
		}
		value = value || rhs
	}
	return value, nil
}

func (p *tagParser) parseAnd() (bool, error) {
	value, err := p.parseNot()
	if err != nil {
		return false, err
	}
	for p.peek() == "&&" {
		p.pos++
		rhs, err := p.parseNot()
		if err != nil {
			return false, err
		}
		value = value && rhs
	}
	return value, nil
}

func (p *tagParser) parseNot() (bool, error) {
	if p.peek() == "!" {
		p.pos++
		value, err := p.parseNot()
		if err != nil {
			return false, err
		}
		return !value, nil
	}
	return p.parseAtom()
}

func (p *tagParser) parseAtom() (bool, error) {
	switch p.peek() {
	case "(":
		p.pos++
		value, err := p.parseOr()
		if err != nil {
			return false, err
		}
		if p.peek() != ")" {
			return false, fmt.Errorf("missing closing parenthesis")
		}
		p.pos++
		return value, nil
	case "tag":
		token := p.tokens[p.pos]
		p.pos++
		return p.tags[token.text], nil
	default:
		return false, fmt.Errorf("unexpected token %q", p.peek())
	}
}

func (p *tagParser) peek() string {
	if p.pos >= len(p.tokens) {
		return ""
	}
	return p.tokens[p.pos].kind
}
