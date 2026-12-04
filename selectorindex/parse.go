package selectorindex

import (
	"fmt"
	"unicode"
	"unicode/utf8"
)

type tokenKind int

const (
	tokenEOF tokenKind = iota
	tokenIdent
	tokenComma
	tokenLParen
	tokenRParen
	tokenEq
	tokenDoubleEq
	tokenNotEq
	tokenBang
)

type token struct {
	kind tokenKind
	text string
	pos  int
}

type tokenizer struct {
	input string
	pos   int
}

func tokenizeSelector(input string) []token {
	lexer := &tokenizer{input: input}
	tokens := make([]token, 0, len(input))
	for {
		tok := lexer.next()
		tokens = append(tokens, tok)
		if tok.kind == tokenEOF {
			return tokens
		}
	}
}

func (l *tokenizer) next() token {
	for l.pos < len(l.input) {
		r, size := utf8.DecodeRuneInString(l.input[l.pos:])
		if !unicode.IsSpace(r) {
			break
		}
		l.pos += size
	}

	start := l.pos
	if l.pos >= len(l.input) {
		return token{kind: tokenEOF, pos: start}
	}

	ch := l.input[l.pos]
	switch ch {
	case ',':
		l.pos++
		return token{kind: tokenComma, text: ",", pos: start}
	case '(':
		l.pos++
		return token{kind: tokenLParen, text: "(", pos: start}
	case ')':
		l.pos++
		return token{kind: tokenRParen, text: ")", pos: start}
	case '!':
		if l.pos+1 < len(l.input) && l.input[l.pos+1] == '=' {
			l.pos += 2
			return token{kind: tokenNotEq, text: "!=", pos: start}
		}
		l.pos++
		return token{kind: tokenBang, text: "!", pos: start}
	case '=':
		if l.pos+1 < len(l.input) && l.input[l.pos+1] == '=' {
			l.pos += 2
			return token{kind: tokenDoubleEq, text: "==", pos: start}
		}
		l.pos++
		return token{kind: tokenEq, text: "=", pos: start}
	default:
		for l.pos < len(l.input) {
			r, size := utf8.DecodeRuneInString(l.input[l.pos:])
			if unicode.IsSpace(r) || isSelectorDelimiterRune(r) {
				break
			}
			l.pos += size
		}
		return token{kind: tokenIdent, text: l.input[start:l.pos], pos: start}
	}
}

func isSelectorDelimiterRune(r rune) bool {
	switch r {
	case ',', '(', ')', '!', '=':
		return true
	default:
		return false
	}
}

type tokenParser struct {
	tokens []token
	pos    int
}

func (p *tokenParser) peek() token {
	if p.pos >= len(p.tokens) {
		return token{kind: tokenEOF}
	}
	return p.tokens[p.pos]
}

func (p *tokenParser) next() token {
	tok := p.peek()
	if p.pos < len(p.tokens) {
		p.pos++
	}
	return tok
}

func parseErrorf(pos int, format string, args ...any) error {
	return &ParseError{Position: pos, Message: fmt.Sprintf(format, args...)}
}
