package streamlex

// sEscape handles the backslash escape states of a double quoted string.
func (l *Lexer) sEscape(c byte, f *frame) {
	switch l.state {
	case stEscape:
		l.escStart(c, f)
	case stEscHex, stEscU, stEscBigU:
		l.escDigits(c, f)
	}
}

func (l *Lexer) escStart(c byte, f *frame) {
	p := l.escBegin
	switch c {
	case 'n':
		l.writeBody(f, '\n', p)
		l.state = stString
	case 't':
		l.writeBody(f, '\t', p)
		l.state = stString
	case 'r':
		l.writeBody(f, '\r', p)
		l.state = stString
	case 'a':
		l.writeBody(f, 0x07, p)
		l.state = stString
	case 'b':
		l.writeBody(f, 0x08, p)
		l.state = stString
	case 'f':
		l.writeBody(f, 0x0C, p)
		l.state = stString
	case 'v':
		l.writeBody(f, 0x0B, p)
		l.state = stString
	case '0':
		l.writeBody(f, 0, p)
		l.state = stString
	case '\\':
		l.writeBody(f, '\\', p)
		l.state = stString
	case '"':
		l.writeBody(f, '"', p)
		l.state = stString
	case 'x':
		l.escKind = stEscHex
		l.escNeed = 2
		l.escNib = 0
		l.escValue = 0
		l.state = stEscHex
	case 'u':
		l.escKind = stEscU
		l.escNeed = 4
		l.escNib = 0
		l.escValue = 0
		l.state = stEscU
	case 'U':
		l.escKind = stEscBigU
		l.escNeed = 8
		l.escNib = 0
		l.escValue = 0
		l.state = stEscBigU
	default:
		l.fail(l.curPos(), "invalid escape sequence")
	}
}

func (l *Lexer) escDigits(c byte, f *frame) {
	if !isHex(c) {
		l.fail(l.curPos(), "invalid hexadecimal digit in escape sequence")
		return
	}
	l.escValue = l.escValue*16 + rune(hexVal(c))
	l.escNib++
	if l.escNib < l.escNeed {
		return
	}
	// all digits collected
	r := l.escValue
	switch l.escKind {
	case stEscHex:
		if !l.writeBody(f, byte(r), l.escBegin) {
			return
		}
		l.state = stString
	case stEscU:
		if l.pendingLowSurrogate {
			l.lowSurrogateDone(f, r)
		} else {
			l.finishUnicode4(f, r)
		}
	case stEscBigU:
		if r > 0x10FFFF || (r >= 0xD800 && r <= 0xDFFF) {
			l.fail(l.escBegin, "invalid Unicode code point in \\U escape")
			return
		}
		if !l.writeRune(f, r, l.escBegin) {
			return
		}
		l.state = stString
	}
}

func (l *Lexer) finishUnicode4(f *frame, r rune) {
	switch {
	case r >= 0xD800 && r <= 0xDBFF:
		// high surrogate: the very next sequence must be \uXXXX low surrogate
		l.surrValue = r
		l.surrPos = l.escBegin
		l.pendingLowSurrogate = true
		l.state = stString
	case r >= 0xDC00 && r <= 0xDFFF:
		if l.pendingLowSurrogate {
			l.lowSurrogateDone(f, r)
			return
		}
		l.fail(l.escBegin, "unexpected low surrogate escape without a high surrogate")
	default:
		if l.pendingLowSurrogate {
			l.fail(l.surrPos, "high surrogate escape not followed by a low surrogate")
			return
		}
		if !l.writeRune(f, r, l.escBegin) {
			return
		}
		l.state = stString
	}
}

// lowSurrogateDone validates and combines a low surrogate after a high half.
func (l *Lexer) lowSurrogateDone(f *frame, low rune) {
	if low < 0xDC00 || low > 0xDFFF {
		l.fail(l.surrPos, "high surrogate escape not followed by a low surrogate")
		return
	}
	combined := 0x10000 + (l.surrValue-0xD800)<<10 + (low - 0xDC00)
	if !l.writeRune(f, combined, l.surrPos) {
		return
	}
	l.pendingLowSurrogate = false
	l.state = stString
}
