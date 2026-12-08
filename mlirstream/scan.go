package mlirstream

func (l *Lexer) scanDefaultInner(b byte, p Pos) error {
	switch {
	case b == ' ' || b == '\t' || b == '\r' || b == '\n':
		if l.tokOn {
			if err := l.finishToken(); err != nil {
				return err
			}
		}
		if b == '\n' {
			l.endActiveOp()
		}
		return nil
	case b == '/':
		if l.tokOn {
			if err := l.finishToken(); err != nil {
				return err
			}
		}
		l.mode = mSlash
		return nil
	case b == '"':
		if l.tokOn {
			if err := l.finishToken(); err != nil {
				return err
			}
		}
		return l.openString(p)
	case b == '^' && !l.tokOn:
		l.tokOn = true
		l.tokStart = p
		l.tokLen = 0
		return l.appendToken(b)
	case isTokenByte(b):
		if !l.tokOn {
			l.tokOn = true
			l.tokStart = p
			l.tokLen = 0
		}
		return l.appendToken(b)
	case isPunct(b):
		if l.tokOn {
			if err := l.finishToken(); err != nil {
				return err
			}
		}
		return l.handlePunct(b, p)
	default:
		return l.fail(ErrIllegalIdent, p, errIllegalIdent)
	}
}

func isTokenByte(b byte) bool {
	switch b {
	case '(', ')', '{', '}', '[', ']', '<', '>', '=', ',', ':', ';', '"', '/':
		return false
	case ' ', '\t', '\r', '\n':
		return false
	default:
		return b >= 0x21 && b < 0x7f || b >= 0x80
	}
}

func isPunct(b byte) bool {
	switch b {
	case '(', ')', '{', '}', '[', ']', '<', '>', '=', ',', ':', ';':
		return true
	default:
		return false
	}
}

func (l *Lexer) scanDefault(b byte, p Pos) error {
	// A leading '-' begins either a negative number or an arrow '->'.
	if b == '-' && !l.tokOn {
		l.tokOn = true
		l.tokStart = p
		l.tokLen = 0
		return l.appendToken(b)
	}
	return l.scanDefaultInner(b, p)
}

func (l *Lexer) appendToken(b byte) error {
	if l.tokLen >= maxTokenSize {
		return l.fail(ErrTokenLimit, l.curPos(), errTokenLimit)
	}
	l.tokBuf[l.tokLen] = b
	l.tokLen++
	return nil
}

type tokenKind uint8

const (
	tkIdent tokenKind = iota
	tkNumber
	tkSSA
	tkCaret
	tkAlias
	tkIllegal
)

func classifyToken(t []byte) tokenKind {
	if len(t) == 1 && t[0] == '-' {
		return tkIdent // structural arrow component; routed but not emitted
	}
	switch t[0] {
	case '%':
		return tkSSA
	case '^':
		return tkCaret
	case '!', '#':
		return tkAlias
	case '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '-':
		if looksNumeric(t) {
			return tkNumber
		}
	}
	if validBareword(t) {
		return tkIdent
	}
	return tkIllegal
}

func looksNumeric(t []byte) bool {
	hasDigit := false
	for _, b := range t {
		switch {
		case b >= '0' && b <= '9':
			hasDigit = true
		case b == 'x' || b == 'X' || b == 'e' || b == 'E' ||
			b == '.' || b == '+' || b == '-' || b == '_':
		default:
			if !isHexLetter(b) {
				return false
			}
		}
	}
	return hasDigit
}

func isHexLetter(b byte) bool {
	return b >= 'a' && b <= 'f' || b >= 'A' && b <= 'F'
}

func validBareword(t []byte) bool {
	if !isIdentStart(t[0]) && !isDigit(t[0]) {
		return false
	}
	for _, b := range t[1:] {
		if !isIdentPart(b) {
			return false
		}
	}
	return true
}

func isDigit(b byte) bool { return b >= '0' && b <= '9' }

func isIdentStart(b byte) bool {
	return b == '_' || b == '$' || b == '@' || b == '^' ||
		b >= 'a' && b <= 'z' || b >= 'A' && b <= 'Z' || b >= 0x80
}

func isIdentPart(b byte) bool {
	return isIdentStart(b) ||
		b >= '0' && b <= '9' || b == '.' || b == '-'
}

func validPrefixed(t []byte) bool {
	if len(t) < 2 {
		return false
	}
	for _, b := range t[1:] {
		if !isIdentPart(b) {
			return false
		}
	}
	return true
}

func (l *Lexer) finishToken() error {
	t := l.tokBuf[:l.tokLen]
	r := Range{Start: l.tokStart, End: l.curPos()}
	l.tokOn = false

	kind := classifyToken(t)
	switch kind {
	case tkSSA, tkCaret, tkAlias:
		if !validPrefixed(t) {
			return l.fail(ErrIllegalIdent, r.Start, errIllegalIdent)
		}
	case tkIllegal:
		return l.fail(ErrIllegalIdent, r.Start, errIllegalIdent)
	}

	if err := l.dispatchToken(kind, t, r); err != nil {
		return err
	}
	l.tokLen = 0
	return nil
}

// dispatchToken routes a completed token according to the innermost frame.
func (l *Lexer) dispatchToken(kind tokenKind, t []byte, r Range) error {
	top := l.top()
	switch top.class {
	case fDict:
		return l.dictToken(kind, t, r)
	case fPending:
		// A bareword could be either an attribute key or the first body op.
		// Keep it pending; '=' resolves to a dict, any other signal resolves
		// to a region.
		if kind == tkIdent {
			top.flags |= ffCand
			top.keyStart = r.Start
			top.keyLen = len(t)
			if string(t) == "dense" {
				l.denseValue = true
			}
			return nil
		}
		if err := l.resolvePending(false); err != nil {
			return err
		}
		return l.regionToken(kind, t, r)
	case fAngle, fParen, fSquare:
		top.flags &^= ffCand
		top.flags &^= ffKeyAwait
		return nil
	default:
		return l.regionToken(kind, t, r)
	}
}

func (l *Lexer) dictToken(kind tokenKind, t []byte, r Range) error {
	top := l.top()
	if kind == tkIdent {
		if len(t) == 1 && t[0] == '-' {
			return nil
		}
		if top.flags&ffKeyAwait != 0 {
			if string(t) == "dense" {
				l.denseValue = true
				return nil
			}
			// Other bareword terminal values (true, unit, enums...).
			if err := l.emit(EvAttrValue, r, t, nil); err != nil {
				return err
			}
			top.flags &^= ffKeyAwait
			return nil
		}
		// Potential attribute key; the decision is confirmed on '='.
		top.flags |= ffCand
		top.keyStart = r.Start
		top.keyLen = len(t)
		if string(t) == "dense" {
			l.denseValue = true
		}
		return nil
	}
	if kind == tkNumber || kind == tkSSA || kind == tkCaret || kind == tkAlias {
		if err := l.emit(EvAttrValue, r, t, nil); err != nil {
			return err
		}
		top.flags &^= ffCand
		top.flags &^= ffKeyAwait
	}
	return nil
}

func (l *Lexer) regionToken(kind tokenKind, t []byte, r Range) error {
	top := l.top()

	if l.blockOn {
		// Tokens inside the block argument list are structural.
		return nil
	}
	if kind == tkIdent && len(t) == 1 && t[0] == '-' {
		return nil
	}
	if top.flags&ffType != 0 {
		return nil
	}
	if top.bodyOpen && kind == tkSSA && !l.blockOn {
		// An SSA result assignment starts a fresh statement in the body.
		top.sub = subBody
		top.flags &^= ffType
	}

	// A caret token in statement position starts a basic block label.
	if kind == tkCaret && (top.sub == subNone || top.sub == subBody) {
		l.blockOn = true
		l.blockStart = r.Start
		return nil
	}

	switch top.sub {
	case subNone:
		if kind == tkIdent && isIdentStart(t[0]) {
			if top.class != fRoot {
				top.sub = subActive
			}
			return l.emit(EvOpHeader, r, t, nil)
		}
		return nil

	case subActive:
		// Remaining header and operand/type tokens are structural.
		return nil

	default: // subBody
		if kind == tkIdent && isIdentStart(t[0]) {
			top.sub = subActive
			return l.emit(EvOpHeader, r, t, nil)
		}
		return nil
	}
}
