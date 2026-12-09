package sparql

import (
	"net/url"
)

type declarationState uint8

const (
	declNone declarationState = iota
	declBase
	declPrefixLabel
	declPrefixIRI
)

type literalPending struct {
	span           Span
	value          string
	language       string
	dataTypeMarker bool
}

type frame struct {
	delimiter  byte
	boundary   BoundaryKind
	start      Span
	query      StatementKind
	queryStart Position
	hasContent bool
}

// Parser is an incremental, event-driven SPARQL 1.1 parser. It implements
// io.Writer: call Write with arbitrary byte chunks and Close at end of input.
// A Parser is not safe for concurrent use.
type Parser struct {
	handler Handler
	scanner *Scanner

	base     string
	prefixes map[string]string

	frames []frame

	literal *literalPending

	decl       declarationState
	declSpan   Span
	prefixName string

	statementActive bool
	statementKind   StatementKind
	statementStart  Position

	roleHint BoundaryKind

	documentStart Position
	started       bool
	finished      bool
	failed        error
}

// NewStreamParser creates a streaming parser.
func NewStreamParser(handler Handler, options ...Option) *Parser {
	cfg := config{handler: handler}
	for _, option := range options {
		option(&cfg)
	}
	if cfg.handler == nil {
		cfg.handler = HandlerFunc(func(Event) error { return nil })
	}
	p := &Parser{
		handler:  cfg.handler,
		prefixes: make(map[string]string),
	}
	p.scanner = NewScanner(p.handleToken)
	return p
}

// NewParser is an alias for NewStreamParser.
func NewParser(handler Handler, options ...Option) *Parser {
	return NewStreamParser(handler, options...)
}

// Write feeds one arbitrary byte chunk. It always consumes the complete chunk
// unless the parser has already failed.
func (p *Parser) Write(data []byte) (int, error) {
	if p.failed != nil {
		return len(data), p.failed
	}
	if len(data) == 0 {
		return 0, nil
	}
	if err := p.ensureStarted(); err != nil {
		p.failed = err
		return len(data), err
	}
	if err := p.scanner.Feed(data); err != nil {
		p.failed = err
		return len(data), err
	}
	return len(data), nil
}

// Feed is a convenience wrapper around Write.
func (p *Parser) Feed(data []byte) error {
	_, err := p.Write(data)
	return err
}

// Close signals end of input, flushes the final statement/literal and checks
// delimiter balance.
func (p *Parser) Close() error {
	if p.finished {
		return p.failed
	}
	p.finished = true
	if err := p.ensureStarted(); err != nil {
		p.failed = err
		return err
	}

	if p.failed == nil {
		if err := p.scanner.Finish(); err != nil {
			p.failed = err
			return err
		}
	}
	if p.failed != nil {
		return p.failed
	}

	if p.decl != declNone {
		err := parseError(ErrSyntax, p.declSpan.Start, p.scanner.CurrentPosition(),
			"incomplete BASE or PREFIX declaration")
		p.failed = err
		return err
	}
	if p.literal != nil {
		if err := p.flushLiteral(); err != nil {
			p.failed = err
			return err
		}
	}
	if len(p.frames) > 0 {
		first := p.frames[0]
		err := parseError(ErrUnbalanced, first.start.Start, p.scanner.CurrentPosition(),
			"unclosed '%c' delimiter", first.delimiter)
		p.failed = err
		return err
	}
	if p.statementActive {
		if err := p.endStatement(p.scanner.CurrentPosition()); err != nil {
			p.failed = err
			return err
		}
	}
	if err := p.emit(Event{
		Type: EventDocumentEnd,
		Span: Span{Start: p.documentStart, End: p.scanner.CurrentPosition()},
	}); err != nil {
		p.failed = err
		return err
	}
	return nil
}

func (p *Parser) ensureStarted() error {
	if p.started {
		return nil
	}
	p.started = true
	p.documentStart = p.scanner.CurrentPosition()
	return p.emit(Event{
		Type: EventDocumentStart,
		Span: Span{Start: p.documentStart, End: p.documentStart},
	})
}

func (p *Parser) emit(event Event) error {
	return p.handler.HandleEvent(event)
}

func (p *Parser) depth() int { return len(p.frames) }

func (p *Parser) handleToken(tok Token) error {
	if p.failed != nil {
		return p.failed
	}

	if tok.Kind != TokenPunctuation || (tok.Text != "]" && tok.Text != "}" && tok.Text != ")") {
		if n := len(p.frames); n > 0 {
			p.frames[n-1].hasContent = true
		}
	}

	if tok.Kind == TokenComment {
		return p.emit(Event{
			Type: EventComment, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text, Value: tok.Value,
		})
	}

	if p.decl != declNone {
		return p.handleDeclarationToken(tok)
	}

	if p.literal != nil {
		handled, err := p.handleLiteralContinuation(tok)
		if err != nil || handled {
			return err
		}
		if err := p.flushLiteral(); err != nil {
			return err
		}
	}

	if tok.Kind == TokenKeyword && (tok.Keyword == "BASE" || tok.Keyword == "PREFIX") {
		if p.statementActive {
			if err := p.endStatement(tok.Span.Start); err != nil {
				return err
			}
		}
		return p.handleDeclarationKeyword(tok)
	}

	if !p.statementActive {
		p.beginStatement(tok)
	}

	if tok.Kind == TokenKeyword {
		if err := p.noteKeyword(tok); err != nil {
			return err
		}
	}

	switch tok.Kind {
	case TokenString:
		p.literal = &literalPending{span: tok.Span, value: tok.Value}
		return nil
	case TokenIRI:
		iri := p.resolveIRI(tok.Value)
		return p.emit(Event{
			Type: EventIRI, Span: tok.Span, Depth: p.depth(),
			Text: tok.Value, IRI: iri,
		})
	case TokenPrefixedName:
		iri, err := p.expandPrefixed(tok)
		if err != nil {
			return err
		}
		return p.emit(Event{
			Type: EventPrefixedName, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text, IRI: iri, Prefix: tok.Prefix, Local: tok.Local,
		})
	case TokenBlankNode:
		return p.emit(Event{
			Type: EventBlankNode, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text,
		})
	case TokenVariable:
		return p.emit(Event{
			Type: EventVariable, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text,
		})
	case TokenNumber:
		return p.emit(Event{
			Type: EventNumber, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text, Value: tok.Value,
		})
	case TokenComment:
		return p.emit(Event{
			Type: EventComment, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text, Value: tok.Value,
		})
	case TokenKeyword:
		return p.emit(Event{
			Type: EventKeyword, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text, Keyword: tok.Keyword, Statement: p.statementKind,
		})
	case TokenLangTag:
		return parseError(ErrSyntax, tok.Span.Start, tok.Span.End,
			"language tag without a preceding literal")
	case TokenPunctuation:
		return p.handlePunctuation(tok)
	default:
		return p.emit(Event{
			Type: EventWord, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text, Value: tok.Value,
		})
	}
}

func (p *Parser) beginStatement(tok Token) {
	p.statementActive = true
	p.statementStart = tok.Span.Start
	p.statementKind = StatementUnknown
	if tok.Kind == TokenKeyword {
		if kind, ok := queryLeadingKeywords[tok.Keyword]; ok {
			p.statementKind = kind
		} else if kind, ok := updateLeadingKeywords[tok.Keyword]; ok {
			p.statementKind = kind
		} else if tok.Keyword == "WITH" {
			p.statementKind = StatementWith
		}
	}
	_ = p.emit(Event{
		Type: EventStatementStart, Span: tok.Span, Depth: p.depth(),
		Statement: p.statementKind,
	})
}

func (p *Parser) endStatement(end Position) error {
	if !p.statementActive {
		return nil
	}
	event := Event{
		Type:      EventStatementEnd,
		Span:      Span{Start: p.statementStart, End: end},
		Depth:     p.depth(),
		Statement: p.statementKind,
	}
	p.statementActive = false
	p.statementKind = StatementUnknown
	return p.emit(event)
}

func (p *Parser) noteKeyword(tok Token) error {
	switch tok.Keyword {
	case "WHERE":
		p.roleHint = BoundaryWhere
	case "GRAPH":
		p.roleHint = BoundaryGraph
	case "INSERT":
		p.roleHint = BoundaryInsert
		if p.statementKind == StatementUnknown || p.statementKind == StatementInsert {
			p.statementKind = StatementInsert
		}
	case "DELETE":
		p.roleHint = BoundaryDelete
		if p.statementKind == StatementUnknown || p.statementKind == StatementDelete {
			p.statementKind = StatementDelete
		}
	case "DATA":
		if p.roleHint == BoundaryInsert {
			p.roleHint = BoundaryData
			p.statementKind = StatementInsertData
		} else if p.roleHint == BoundaryDelete {
			p.roleHint = BoundaryData
			p.statementKind = StatementDeleteData
		}
	case "WITH":
		p.statementKind = StatementWith
	case "LOAD":
		p.statementKind = StatementLoad
	case "CLEAR":
		p.statementKind = StatementClear
	case "DROP":
		p.statementKind = StatementDrop
	case "ADD":
		p.statementKind = StatementAdd
	case "MOVE":
		p.statementKind = StatementMove
	case "COPY":
		p.statementKind = StatementCopy
	case "CREATE":
		p.statementKind = StatementCreate
	case "SELECT", "CONSTRUCT", "ASK", "DESCRIBE":
		kind := queryLeadingKeywords[tok.Keyword]
		if n := len(p.frames); n > 0 && p.frames[n-1].delimiter == '{' && p.frames[n-1].query == "" {
			p.frames[n-1].query = kind
			p.frames[n-1].queryStart = tok.Span.Start
			if err := p.emit(Event{
				Type: EventSubqueryStart, Span: tok.Span, Depth: n,
				Keyword: tok.Keyword, Statement: kind,
			}); err != nil {
				return err
			}
		}
		if p.statementKind == StatementUnknown || p.depth() == 0 {
			p.statementKind = kind
		}
		if p.depth() == 0 {
			p.roleHint = BoundaryWhere
		}
	}
	return nil
}

func (p *Parser) handleDeclarationKeyword(tok Token) error {
	if tok.Keyword == "BASE" {
		p.decl = declBase
		p.declSpan = tok.Span
	} else {
		p.decl = declPrefixLabel
		p.declSpan = tok.Span
		p.prefixName = ""
	}
	return p.emit(Event{
		Type: EventKeyword, Span: tok.Span, Depth: p.depth(),
		Text: tok.Text, Keyword: tok.Keyword,
	})
}

func (p *Parser) handleDeclarationToken(tok Token) error {
	switch p.decl {
	case declBase:
		if tok.Kind != TokenIRI {
			return parseError(ErrSyntax, tok.Span.Start, tok.Span.End,
				"BASE requires an IRI reference")
		}
		iri := p.resolveIRI(tok.Value)
		p.base = iri
		p.decl = declNone
		return p.emit(Event{
			Type: EventBaseDecl, Span: Span{Start: p.declSpan.Start, End: tok.Span.End},
			Depth: p.depth(), IRI: iri, Text: tok.Value,
		})

	case declPrefixLabel:
		if tok.Kind == TokenPrefixedName && tok.Local == "" {
			p.prefixName = tok.Prefix
			p.decl = declPrefixIRI
			return nil
		}
		return parseError(ErrSyntax, tok.Span.Start, tok.Span.End,
			"PREFIX requires a prefix label followed by ':'")

	case declPrefixIRI:
		if tok.Kind != TokenIRI {
			return parseError(ErrSyntax, tok.Span.Start, tok.Span.End,
				"PREFIX requires an IRI reference after the prefix label")
		}
		iri := p.resolveIRI(tok.Value)
		p.prefixes[p.prefixName] = iri
		p.decl = declNone
		return p.emit(Event{
			Type: EventPrefixDecl, Span: Span{Start: p.declSpan.Start, End: tok.Span.End},
			Depth: p.depth(), Prefix: p.prefixName, IRI: iri, Text: tok.Value,
		})
	default:
		return nil
	}
}

func (p *Parser) handleLiteralContinuation(tok Token) (bool, error) {
	lit := p.literal
	if tok.Kind == TokenLangTag && !lit.dataTypeMarker {
		event := Event{
			Type: EventLiteral, Span: Span{Start: lit.span.Start, End: tok.Span.End},
			Depth: p.depth(), Value: lit.value, Language: tok.Language,
		}
		p.literal = nil
		return true, p.emit(event)
	}
	if tok.Kind == TokenPunctuation && tok.Text == "^^" && !lit.dataTypeMarker {
		lit.dataTypeMarker = true
		return true, p.emit(Event{
			Type: EventPunctuation, Span: tok.Span, Depth: p.depth(),
			Text: "^^", Value: "^^",
		})
	}
	if lit.dataTypeMarker && (tok.Kind == TokenIRI || tok.Kind == TokenPrefixedName) {
		dataType, err := p.resolveTokenIRI(tok)
		if err != nil {
			return true, err
		}
		event := Event{
			Type: EventLiteral, Span: Span{Start: lit.span.Start, End: tok.Span.End},
			Depth: p.depth(), Value: lit.value, DataType: dataType,
		}
		p.literal = nil
		return true, p.emit(event)
	}
	if lit.dataTypeMarker {
		return true, parseError(ErrSyntax, tok.Span.Start, tok.Span.End,
			"'^^' requires an IRI or prefixed datatype name")
	}
	return false, nil
}

func (p *Parser) flushLiteral() error {
	if p.literal == nil {
		return nil
	}
	lit := p.literal
	p.literal = nil
	return p.emit(Event{
		Type: EventLiteral, Span: lit.span, Depth: p.depth(), Value: lit.value,
	})
}

func (p *Parser) handlePunctuation(tok Token) error {
	switch tok.Text {
	case "{":
		if err := p.emit(Event{
			Type: EventPunctuation, Span: tok.Span, Depth: p.depth(),
			Text: "{", Value: "{",
		}); err != nil {
			return err
		}
		role := p.roleHint
		if role == "" {
			role = BoundaryGroup
		}
		frame := frame{delimiter: '{', boundary: role, start: tok.Span}
		p.frames = append(p.frames, frame)
		p.roleHint = BoundaryUnknown
		return p.emit(Event{
			Type: EventGroupStart, Span: tok.Span, Depth: p.depth(),
			Boundary: role,
		})

	case "}":
		if err := p.emit(Event{
			Type: EventPunctuation, Span: tok.Span, Depth: p.depth(),
			Text: "}", Value: "}",
		}); err != nil {
			return err
		}
		if len(p.frames) == 0 || p.frames[len(p.frames)-1].delimiter != '{' {
			return parseError(ErrUnbalanced, tok.Span.Start, tok.Span.End,
				"unexpected '}' without matching '{'")
		}
		frame := p.frames[len(p.frames)-1]
		p.frames = p.frames[:len(p.frames)-1]
		if frame.query != "" {
			if err := p.emit(Event{
				Type:  EventSubqueryEnd,
				Span:  Span{Start: frame.queryStart, End: tok.Span.End},
				Depth: p.depth(), Statement: frame.query,
			}); err != nil {
				return err
			}
		}
		return p.emit(Event{
			Type: EventGroupEnd, Span: tok.Span, Depth: p.depth(),
			Boundary: frame.boundary,
		})

	case "[":
		if err := p.emit(Event{
			Type: EventPunctuation, Span: tok.Span, Depth: p.depth(),
			Text: "[", Value: "[",
		}); err != nil {
			return err
		}
		p.frames = append(p.frames, frame{delimiter: '[', boundary: BoundaryGroup, start: tok.Span})
		return p.emit(Event{
			Type: EventGroupStart, Span: tok.Span, Depth: p.depth(),
			Boundary: BoundaryGroup,
		})

	case "]":
		if err := p.emit(Event{
			Type: EventPunctuation, Span: tok.Span, Depth: p.depth(),
			Text: "]", Value: "]",
		}); err != nil {
			return err
		}
		if len(p.frames) == 0 || p.frames[len(p.frames)-1].delimiter != '[' {
			return parseError(ErrUnbalanced, tok.Span.Start, tok.Span.End,
				"unexpected ']' without matching '['")
		}
		frame := p.frames[len(p.frames)-1]
		p.frames = p.frames[:len(p.frames)-1]
		if err := p.emit(Event{
			Type: EventGroupEnd, Span: tok.Span, Depth: p.depth(),
			Boundary: BoundaryGroup,
		}); err != nil {
			return err
		}
		if !frame.hasContent {
			return p.emit(Event{
				Type: EventBlankNode, Span: Span{Start: frame.start.Start, End: tok.Span.End},
				Depth: p.depth(), Text: "[]",
			})
		}
		return p.emit(Event{
			Type: EventBlankNode, Span: Span{Start: frame.start.Start, End: tok.Span.End},
			Depth: p.depth(),
		})

	case "(":
		if err := p.emit(Event{
			Type: EventPunctuation, Span: tok.Span, Depth: p.depth(),
			Text: "(", Value: "(",
		}); err != nil {
			return err
		}
		p.frames = append(p.frames, frame{delimiter: '(', start: tok.Span})
		return nil

	case ")":
		if err := p.emit(Event{
			Type: EventPunctuation, Span: tok.Span, Depth: p.depth(),
			Text: ")", Value: ")",
		}); err != nil {
			return err
		}
		if len(p.frames) == 0 || p.frames[len(p.frames)-1].delimiter != '(' {
			return parseError(ErrUnbalanced, tok.Span.Start, tok.Span.End,
				"unexpected ')' without matching '('")
		}
		p.frames = p.frames[:len(p.frames)-1]
		return nil

	case ".", ";":
		if err := p.emit(Event{
			Type: EventPunctuation, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text, Value: tok.Text,
		}); err != nil {
			return err
		}
		if p.depth() == 0 {
			return p.endStatement(tok.Span.End)
		}
		return nil

	default:
		return p.emit(Event{
			Type: EventPunctuation, Span: tok.Span, Depth: p.depth(),
			Text: tok.Text, Value: tok.Text,
		})
	}
}

func (p *Parser) resolveTokenIRI(tok Token) (string, error) {
	if tok.Kind == TokenIRI {
		return p.resolveIRI(tok.Value), nil
	}
	return p.expandPrefixed(tok)
}

func (p *Parser) expandPrefixed(tok Token) (string, error) {
	namespace, ok := p.prefixes[tok.Prefix]
	if !ok {
		return "", parseError(ErrUnknownPrefix, tok.Span.Start, tok.Span.End,
			"undeclared prefix %q", tok.Prefix)
	}
	return namespace + tok.Local, nil
}

func (p *Parser) resolveIRI(ref string) string {
	if ref == "" {
		return p.base
	}
	if hasURIScheme(ref) || p.base == "" {
		return ref
	}
	base, err := url.Parse(p.base)
	if err != nil {
		return ref
	}
	reference, err := url.Parse(ref)
	if err != nil {
		return ref
	}
	return base.ResolveReference(reference).String()
}

func hasURIScheme(value string) bool {
	if value == "" || !isSchemeStart(value[0]) {
		return false
	}
	for i := 0; i < len(value); i++ {
		c := value[i]
		if c == ':' {
			return i > 0
		}
		if !(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '+' || c == '-' || c == '.') {
			return false
		}
	}
	return false
}

func isSchemeStart(c byte) bool {
	return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z'
}
