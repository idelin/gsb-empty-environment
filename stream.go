package lexer

import (
	"fmt"
	"io"
	"strings"
)

// pendingText is the bounded text buffer. wsRel points at the start of the
// trailing ASCII-whitespace run relative to buf, or -1 if buf does not end in
// whitespace. wsStart is the absolute offset of that run.
type pendingText struct {
	buf     []byte
	start   position
	wsRel   int
	wsStart int
}

func (p *pendingText) reset() {
	p.buf = p.buf[:0]
	p.start = position{}
	p.wsRel = -1
	p.wsStart = -1
}

func (p *pendingText) appendByte(l *Lexer, b byte, at position, raw bool) {
	if len(p.buf) == 0 {
		p.start = at
	}
	if isSpace(b) {
		if p.wsRel < 0 {
			p.wsRel = len(p.buf)
			p.wsStart = at.offset
		}
	} else {
		p.wsRel = -1
		p.wsStart = -1
	}
	p.buf = append(p.buf, b)
	l.maintainPending(raw)
}

func (p *pendingText) appendBytes(l *Lexer, bs []byte, at position, raw bool) {
	for _, b := range bs {
		p.appendByte(l, b, at, raw)
		at = nextPosition(at, b)
	}
}

func (l *Lexer) maintainPending(raw bool) {
	p := &l.pending
	for {
		n := len(p.buf)
		if n == 0 {
			p.wsRel = -1
			p.wsStart = -1
			return
		}

		if p.wsRel < 0 {
			if n >= textChunkSize {
				l.emitPending(textChunkSize, raw, false)
				continue
			}
			return
		}

		prefix := p.wsRel
		if prefix >= textChunkSize {
			l.emitPending(textChunkSize, raw, false)
			continue
		}

		// If a large non-whitespace prefix is followed by a long whitespace
		// run, move the prefix out first so only pure whitespace remains in
		// the trim-eligible tail.
		if n > maxPendingText && prefix > 0 {
			l.emitPending(prefix, raw, false)
			continue
		}

		if n > maxPendingText {
			// The whitespace run alone exceeded the pending budget. Emit it
			// in deterministic chunks and mark those chunks as potentially
			// removable by a following left-trim tag.
			n = textChunkSize
			if n > len(p.buf) {
				n = len(p.buf)
			}
			l.emitPending(n, raw, true)
			continue
		}
		return
	}
}

func (l *Lexer) emitPending(n int, raw, eligible bool) {
	p := &l.pending
	if n <= 0 || len(p.buf) == 0 {
		return
	}
	if n > len(p.buf) {
		n = len(p.buf)
	}

	text := string(p.buf[:n])
	t := Token{
		Kind:         TokenText,
		Start:        p.start.offset,
		End:          p.start.offset + n,
		Text:         text,
		Value:        text,
		Body:         text,
		Raw:          raw,
		Closed:       true,
		TrimEligible: eligible,
		TrimStart:    -1,
		Line:         p.start.line,
		Column:       p.start.column,
	}
	for i := 0; i < n; i++ {
		p.start = nextPosition(p.start, p.buf[i])
	}
	t.EndLine = p.start.line
	t.EndColumn = p.start.column
	l.appendToken(t)

	p.buf = p.buf[n:]

	if len(p.buf) == 0 {
		p.wsRel = -1
		p.wsStart = -1
		return
	}
	if p.wsRel >= 0 {
		if n <= p.wsRel {
			p.wsRel -= n
		} else {
			p.wsRel = 0
		}
	}
}

func (l *Lexer) flushPending(raw bool) {
	for len(l.pending.buf) > 0 {
		n := textChunkSize
		if n > len(l.pending.buf) {
			n = len(l.pending.buf)
		}
		l.emitPending(n, raw, false)
	}
}

// trimBeforeTag drops the pending trailing whitespace and returns its first
// absolute offset. Non-whitespace text before the run is emitted normally.
func (l *Lexer) trimBeforeTag() int {
	p := &l.pending
	if p.wsRel < 0 {
		l.flushPending(l.mode == modeRaw)
		return -1
	}
	start := p.wsStart
	if p.wsRel > 0 {
		l.emitPending(p.wsRel, l.mode == modeRaw, false)
	}
	p.reset()
	return start
}

func (l *Lexer) finishPending(raw bool) {
	l.flushPending(raw)
	l.pending.reset()
}

func (l *Lexer) textByte(b byte, at position) {
	if b == '{' {
		l.textCand = append(l.textCand[:0], b)
		l.textCandStart = at
		l.mode = modeTextCandidate
		return
	}
	l.pending.appendByte(l, b, at, false)
}

func (l *Lexer) textNormalByte(b byte, at position) {
	if b == '{' {
		l.textCand = append(l.textCand[:0], b)
		l.textCandStart = at
		l.mode = modeTextCandidate
		return
	}
	l.pending.appendByte(l, b, at, false)
}

func (l *Lexer) textCandidateByte(b byte, at position) {
	switch len(l.textCand) {
	case 1:
		if b == '{' || b == '%' || b == '#' {
			l.textCand = append(l.textCand, b)
			return
		}
		l.invalidTextCandidate(b, at)
	case 2:
		if b == '-' {
			trimStart := l.trimBeforeTag()
			opener := append(append([]byte(nil), l.textCand...), b)
			l.startTag(opener, l.textCandStart, nextPosition(at, b), true, trimStart)
			l.textCand = nil
			l.mode = modeTag
			return
		}

		l.finishPending(false)
		opener := append([]byte(nil), l.textCand...)
		l.startTag(opener, l.textCandStart, at, false, -1)
		l.textCand = nil
		l.mode = modeTag
		l.tagByte(b, at)
	default:
		l.invalidTextCandidate(b, at)
	}
}

func (l *Lexer) invalidTextCandidate(b byte, at position) {
	cand := l.textCand
	l.textCand = nil
	l.pending.appendBytes(l, cand, l.textCandStart, false)
	l.textNormalByte(b, at)
}

type tagState struct {
	typ       byte
	open      []byte
	start     position
	bodyStart position

	body []byte

	streamed  bool
	streamBuf []byte
	streamPos position
	streamAbs int

	trimLeft  bool
	trimStart int
	quote     byte
	escaped   bool
}

func (l *Lexer) startTag(open []byte, start, bodyStart position, trimLeft bool, trimStart int) {
	l.tag = tagState{
		typ:       open[1],
		open:      append([]byte(nil), open...),
		start:     start,
		bodyStart: bodyStart,
		trimLeft:  trimLeft,
		trimStart: trimStart,
	}
}

func (l *Lexer) tagByte(b byte, at position) {
	t := &l.tag

	if t.quote != 0 {
		if t.escaped {
			t.escaped = false
			t.appendBody(l, b)
			return
		}
		if b == '\\' {
			t.escaped = true
			t.appendBody(l, b)
			return
		}
		if b == t.quote {
			t.quote = 0
		}
		t.appendBody(l, b)
		return
	}

	if t.typ != '#' && (b == '"' || b == '\'') {
		t.quote = b
		t.appendBody(l, b)
		return
	}

	t.appendBody(l, b)
	buf := t.currentBody()
	if len(buf) >= 2 && tagCloseAt(buf, t.typ) {
		if !t.streamed && len(t.body) > maxTagPending {
			t.enterStream(l)
		}
		l.finishTag(at)
		return
	}
	t.maintain(l)
}

func (t *tagState) appendBody(l *Lexer, b byte) {
	if t.streamed {
		t.streamBuf = append(t.streamBuf, b)
		return
	}
	t.body = append(t.body, b)
}

func (t *tagState) currentBody() []byte {
	if t.streamed {
		return t.streamBuf
	}
	return t.body
}

func tagCloseAt(buf []byte, typ byte) bool {
	n := len(buf)
	switch typ {
	case '{':
		return buf[n-1] == '}' && buf[n-2] == '}'
	case '%':
		return buf[n-1] == '}' && buf[n-2] == '%'
	case '#':
		return buf[n-1] == '}' && buf[n-2] == '#'
	default:
		return false
	}
}

func (t *tagState) maintain(l *Lexer) {
	if !t.streamed {
		if len(t.body) > maxTagPending {
			t.enterStream(l)
		}
		return
	}
	t.flushStream(l, false)
}

func (t *tagState) enterStream(l *Lexer) {
	startKind, _, _ := tagPartKinds(t.typ)
	openText := string(t.open)
	l.appendToken(Token{
		Kind:      startKind,
		Start:     t.start.offset,
		End:       t.bodyStart.offset,
		Text:      openText,
		Value:     "",
		Body:      "",
		TrimLeft:  t.trimLeft,
		TrimStart: t.trimStart,
		Line:      t.start.line,
		Column:    t.start.column,
		EndLine:   t.bodyStart.line,
		EndColumn: t.bodyStart.column,
		Closed:    false,
	})
	t.streamed = true
	t.streamBuf = append([]byte(nil), t.body...)
	t.body = nil
	t.streamPos = t.bodyStart
	t.streamAbs = t.bodyStart.offset
	t.flushStream(l, false)
}

func tagPartKinds(typ byte) (start, body, end Kind) {
	switch typ {
	case '{':
		return TokenVariableStart, TokenVariableBody, TokenVariableEnd
	case '%':
		return TokenBlockStart, TokenBlockBody, TokenBlockEnd
	case '#':
		return TokenCommentStart, TokenCommentBody, TokenCommentEnd
	default:
		return TokenError, TokenError, TokenError
	}
}

func (t *tagState) flushStream(l *Lexer, final bool) {
	keep := 0
	if !final {
		keep = 2
	}
	for len(t.streamBuf) >= textChunkSize+keep {
		n := textChunkSize
		t.emitStreamBody(l, n)
	}
}

func (t *tagState) emitStreamBody(l *Lexer, n int) {
	if n <= 0 || len(t.streamBuf) == 0 {
		return
	}
	if n > len(t.streamBuf) {
		n = len(t.streamBuf)
	}
	_, bodyKind, _ := tagPartKinds(t.typ)
	text := string(t.streamBuf[:n])
	tok := Token{
		Kind:      bodyKind,
		Start:     t.streamAbs,
		End:       t.streamAbs + n,
		Text:      text,
		Value:     text,
		Body:      text,
		TrimStart: -1,
		Line:      t.streamPos.line,
		Column:    t.streamPos.column,
		Closed:    true,
	}
	for i := 0; i < n; i++ {
		t.streamPos = nextPosition(t.streamPos, t.streamBuf[i])
	}
	tok.EndLine = t.streamPos.line
	tok.EndColumn = t.streamPos.column
	l.appendToken(tok)
	t.streamBuf = t.streamBuf[n:]
	t.streamAbs += n
}

func (l *Lexer) finishTag(at position) {
	t := &l.tag
	buf := t.currentBody()
	n := len(buf)

	closeStart := n - 2
	trimRight := false
	if closeStart > 0 && buf[closeStart-1] == '-' {
		trimRight = true
		closeStart--
	}

	bodyPart := append([]byte(nil), buf[:closeStart]...)
	closePart := append([]byte(nil), buf[closeStart:n]...)

	if t.streamed {
		if len(bodyPart) > 0 {
			t.emitStreamBody(l, len(bodyPart))
		}
		closeAbs := t.streamAbs
		_, _, endKind := tagPartKinds(t.typ)
		closeEnd := t.streamPos
		for _, cb := range closePart {
			closeEnd = nextPosition(closeEnd, cb)
		}
		l.appendToken(Token{
			Kind:      endKind,
			Start:     closeAbs,
			End:       closeAbs + len(closePart),
			Text:      string(closePart),
			Value:     "",
			Body:      "",
			TrimRight: trimRight,
			TrimStart: -1,
			Line:      t.streamPos.line,
			Column:    t.streamPos.column,
			EndLine:   closeEnd.line,
			EndColumn: closeEnd.column,
			Closed:    true,
		})
	} else {
		text := string(t.open) + string(bodyPart) + string(closePart)
		value := string(bodyPart)
		kind := TokenVariable
		switch t.typ {
		case '%':
			kind = TokenBlock
		case '#':
			kind = TokenComment
		}
		name := ""
		if t.typ == '%' {
			name = blockName(bodyPart)
		}
		endPos := nextPosition(at, buf[n-1])
		l.appendToken(Token{
			Kind:      kind,
			Start:     t.start.offset,
			End:       at.offset + 1,
			Text:      text,
			Value:     value,
			Body:      value,
			Name:      name,
			TrimLeft:  t.trimLeft,
			TrimRight: trimRight,
			TrimStart: t.trimStart,
			Line:      t.start.line,
			Column:    t.start.column,
			EndLine:   endPos.line,
			EndColumn: endPos.column,
			Closed:    true,
			Raw:       false,
		})

		if t.typ == '%' && name == "raw" && strings.TrimSpace(value) == "raw" {
			l.enterRaw()
		}
	}

	l.tag = tagState{}
	l.skipWS = trimRight
	if l.mode != modeRaw {
		l.mode = modeText
	}
}

type rawState struct {
	cand          []byte
	candStart     position
	candPhase     rawPhase
	candMatch     int
	candTrimLeft  bool
	candTrimRight bool
}

type rawPhase uint8

const (
	rawNone rawPhase = iota
	rawNeedPercent
	rawBeforeKeyword
	rawKeyword
	rawAfterKeyword
	rawDash
	rawPercent
)

func (l *Lexer) enterRaw() {
	l.mode = modeRaw
	l.raw = rawState{}
	l.pending.reset()
}

func (l *Lexer) rawByte(b byte, at position) {
	r := &l.raw
	if r.candPhase == rawNone {
		if b == '{' {
			r.cand = append(r.cand[:0], b)
			r.candStart = at
			r.candPhase = rawNeedPercent
			r.candTrimLeft = false
			r.candTrimRight = false
			return
		}
		l.pending.appendByte(l, b, at, true)
		return
	}
	l.rawCandidateByte(b, at)
}

func (l *Lexer) rawCandidateByte(b byte, at position) {
	r := &l.raw
	r.cand = append(r.cand, b)

	invalid := false
	switch r.candPhase {
	case rawNeedPercent:
		if b == '%' {
			r.candPhase = rawBeforeKeyword
			r.candMatch = 0
		} else {
			invalid = true
		}
	case rawBeforeKeyword:
		if len(r.cand) == 3 && b == '-' {
			r.candTrimLeft = true
		} else if isSpace(b) {
			// Whitespace between {% and endraw is allowed.
		} else if b == 'e' {
			r.candPhase = rawKeyword
			r.candMatch = 1
		} else {
			invalid = true
		}
	case rawKeyword:
		const kw = "endraw"
		if b == kw[r.candMatch] {
			r.candMatch++
			if r.candMatch == len(kw) {
				r.candPhase = rawAfterKeyword
			}
		} else {
			invalid = true
		}
	case rawAfterKeyword:
		switch {
		case isSpace(b):
			// Allowed.
		case b == '-':
			r.candTrimRight = true
			r.candPhase = rawDash
		case b == '%':
			r.candPhase = rawPercent
		default:
			invalid = true
		}
	case rawDash:
		if b == '%' {
			r.candPhase = rawPercent
		} else {
			invalid = true
		}
	case rawPercent:
		if b == '}' {
			l.finishRawEnd(at)
			return
		}
		invalid = true
	default:
		invalid = true
	}

	if len(r.cand) > maxTagPending {
		invalid = true
	}
	if len(r.cand)+len(l.pending.buf) >= MaxPendingBytes {
		invalid = true
	}

	if invalid {
		l.rawCandidateInvalid(b, at)
	}
}

func (l *Lexer) rawCandidateInvalid(b byte, at position) {
	r := &l.raw
	cand := r.cand
	r.cand = nil
	if len(cand) > 0 {
		// Do not swallow the byte that caused the mismatch: it may itself be
		// the start of a valid {% endraw %} tag.
		l.pending.appendBytes(l, cand[:len(cand)-1], r.candStart, true)
	}
	r.candPhase = rawNone
	l.rawByte(b, at)
}

func (l *Lexer) finishRawEnd(at position) {
	r := &l.raw
	trimRight := r.candTrimRight
	trimStart := -1
	if r.candTrimLeft {
		trimStart = l.trimBeforeTag()
	} else {
		l.flushPending(true)
	}

	cand := r.cand
	closeLen := 2
	openLen := 2
	if len(cand) >= 3 && cand[2] == '-' {
		openLen = 3
	}
	if r.candTrimRight {
		closeLen = 3
	}
	if closeLen > len(cand) {
		closeLen = len(cand)
	}
	body := ""
	if openLen <= len(cand)-closeLen {
		body = string(cand[openLen : len(cand)-closeLen])
	}

	l.appendToken(Token{
		Kind:      TokenBlock,
		Start:     r.candStart.offset,
		End:       r.candStart.offset + len(cand),
		Text:      string(cand),
		Value:     body,
		Body:      body,
		Name:      "endraw",
		TrimLeft:  r.candTrimLeft,
		TrimRight: r.candTrimRight,
		TrimStart: trimStart,
		Line:      r.candStart.line,
		Column:    r.candStart.column,
		EndLine:   nextPosition(at, '}').line,
		EndColumn: nextPosition(at, '}').column,
		Closed:    true,
	})

	l.raw = rawState{}
	l.mode = modeText
	l.skipWS = trimRight
}

func (l *Lexer) finishTokens() {
	if l.finished {
		return
	}
	l.finished = true

	switch l.mode {
	case modeTextCandidate:
		if len(l.textCand) == 1 {
			l.pending.appendBytes(l, l.textCand, l.textCandStart, false)
			l.finishPending(false)
		} else {
			l.finishPending(false)
			l.appendToken(Token{
				Kind:      TokenError,
				Start:     l.textCandStart.offset,
				End:       l.textCandStart.offset + len(l.textCand),
				Text:      string(l.textCand),
				Value:     string(l.textCand),
				Body:      string(l.textCand),
				TrimStart: -1,
				Line:      l.textCandStart.line,
				Column:    l.textCandStart.column,
				EndLine:   l.textCandStart.line,
				EndColumn: l.textCandStart.column + len(l.textCand),
				Closed:    false,
			})
			l.setErrorAt(l.textCandStart, "unclosed tag", ErrUnclosedTag)
		}
		l.textCand = nil
	case modeText:
		l.finishPending(false)
	case modeTag:
		l.finishPartialTag()
	case modeRaw:
		if len(l.raw.cand) > 0 {
			l.pending.appendBytes(l, l.raw.cand, l.raw.candStart, true)
			l.raw.cand = nil
		}
		l.finishPending(true)
		l.setErrorAt(l.pos, "missing endraw", ErrUnclosedRaw)
	}

	l.emitEOF()
}

func (l *Lexer) finishPartialTag() {
	t := &l.tag
	if t.streamed {
		if len(t.streamBuf) > 0 {
			t.emitStreamBody(l, len(t.streamBuf))
		}
		l.appendToken(Token{
			Kind:      TokenError,
			Start:     t.streamAbs,
			End:       t.streamAbs,
			Text:      "",
			Value:     "",
			TrimStart: -1,
			Line:      t.streamPos.line,
			Column:    t.streamPos.column,
			Closed:    false,
		})
		l.setErrorAt(t.start, "unclosed tag", ErrUnclosedTag)
		return
	}

	text := string(t.open) + string(t.body)
	endPos := t.start
	for i := 0; i < len(text); i++ {
		endPos = nextPosition(endPos, text[i])
	}
	l.appendToken(Token{
		Kind:      TokenError,
		Start:     t.start.offset,
		End:       t.start.offset + len(text),
		Text:      text,
		Value:     string(t.body),
		Body:      string(t.body),
		Name:      blockName(t.body),
		TrimLeft:  t.trimLeft,
		TrimStart: t.trimStart,
		Line:      t.start.line,
		Column:    t.start.column,
		EndLine:   endPos.line,
		EndColumn: endPos.column,
		Closed:    false,
	})
	l.setErrorAt(t.start, "unclosed tag", ErrUnclosedTag)
}

// Lex tokenizes src (a string or []byte) and returns all tokens except the
// final EOF marker.
func Lex(src any) ([]Token, error) {
	bs, err := asBytes(src)
	if err != nil {
		return nil, err
	}
	l := NewLexer()
	toks, err := l.Feed(bs)
	end, ferr := l.Finish()
	toks = append(toks, end...)
	if err != nil {
		return toks, err
	}
	if ferr != nil {
		return toks, ferr
	}
	return trimEOF(toks), nil
}

// LexBytes is an alias for Lex.
func LexBytes(src []byte) ([]Token, error) { return Lex(src) }

// LexTemplate is an alias for Lex.
func LexTemplate(src any) ([]Token, error) { return Lex(src) }

// LexString tokenizes s and returns all tokens except the final EOF marker.
func LexString(s string) ([]Token, error) { return Lex([]byte(s)) }

// LexAll is like Lex but retains the final EOF token.
func LexAll(src any) ([]Token, error) {
	bs, err := asBytes(src)
	if err != nil {
		return nil, err
	}
	l := NewLexer()
	toks, err := l.Feed(bs)
	end, ferr := l.Finish()
	toks = append(toks, end...)
	if err != nil {
		return toks, err
	}
	return toks, ferr
}

// LexReader reads from r and returns all tokens except the final EOF marker.
func LexReader(r io.Reader) ([]Token, error) {
	l := NewLexer(r)
	var toks []Token
	for {
		t, err := l.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return trimEOF(toks), err
		}
		toks = append(toks, t)
	}
	return trimEOF(toks), nil
}

// Tokenize is an alias for Lex.
func Tokenize(src any) ([]Token, error) { return Lex(src) }

func asBytes(src any) ([]byte, error) {
	switch v := src.(type) {
	case nil:
		return nil, nil
	case []byte:
		return v, nil
	case string:
		return []byte(v), nil
	default:
		return nil, fmt.Errorf("template lexer: unsupported source type %T", src)
	}
}

func trimEOF(toks []Token) []Token {
	for len(toks) > 0 && toks[len(toks)-1].Kind == TokenEOF {
		toks = toks[:len(toks)-1]
	}
	return toks
}

// LiteralText concatenates the literal/raw text tokens and applies pending
// left-trim signals. Tags and comments contribute no literal text. This is
// useful for static template analysis and also demonstrates how TrimStart can
// retroactively remove whitespace chunks that were emitted before a long
// left-trim marker was visible.
func LiteralText(tokens []Token) string {
	type chunk struct {
		start int
		end   int
		text  string
	}
	var chunks []chunk

	for _, tok := range tokens {
		if tok.Kind != TokenText {
			if tok.TrimLeft && tok.TrimStart >= 0 {
				for i := range chunks {
					if chunks[i].end <= tok.TrimStart {
						continue
					}
					if chunks[i].start >= tok.TrimStart {
						chunks[i].text = ""
						chunks[i].end = chunks[i].start
						continue
					}
					cut := tok.TrimStart - chunks[i].start
					if cut < 0 {
						cut = 0
					}
					if cut > len(chunks[i].text) {
						cut = len(chunks[i].text)
					}
					chunks[i].text = chunks[i].text[:cut]
					chunks[i].end = chunks[i].start + cut
				}
			}
			continue
		}
		chunks = append(chunks, chunk{start: tok.Start, end: tok.End, text: tok.Text})
	}

	var b strings.Builder
	for _, c := range chunks {
		b.WriteString(c.text)
	}
	return b.String()
}
