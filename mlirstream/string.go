package mlirstream

// openString enters a string literal mode. A string inside a dense<...> value
// position is a raw hex payload and is decoded incrementally; any other string
// is treated as a structural token and its contents are not buffered.
func (l *Lexer) openString(p Pos) error {
	l.strStart = p
	top := l.top()
	if top.class == fAngle && top.flags&ffDense != 0 {
		l.mode = mDenseString
		l.chunkStart = p
		l.hasNibble = false
		l.denseLen = 0
		return nil
	}
	l.mode = mString
	return nil
}

func (l *Lexer) scanString(b byte, p Pos, dense bool) error {
	switch b {
	case '"':
		return l.closeString(p, dense)
	case '\\':
		if dense {
			l.mode = mDenseEscape
		} else {
			l.mode = mStringEscape
		}
		return nil
	case '\n':
		return l.fail(ErrUnclosedDelimiter, p, errUnclosedDelimiter)
	default:
		if dense {
			return l.denseNibble(b, p)
		}
		return nil
	}
}

func hexVal(b byte) (byte, bool) {
	switch {
	case b >= '0' && b <= '9':
		return b - '0', true
	case b >= 'a' && b <= 'f':
		return b - 'a' + 10, true
	case b >= 'A' && b <= 'F':
		return b - 'A' + 10, true
	default:
		return 0, false
	}
}

// denseNibble pairs two hex characters into one payload byte. The decoded byte
// is appended to the fixed scratch buffer and flushed in bounded chunks, so a
// payload of any length never grows retained memory.
func (l *Lexer) denseNibble(b byte, p Pos) error {
	v, ok := hexVal(b)
	if !ok {
		return l.fail(ErrIllegalIdent, p, errIllegalIdent)
	}
	if !l.hasNibble {
		l.nibble = v
		l.hasNibble = true
		return nil
	}
	l.nibble = l.nibble<<4 | v
	l.hasNibble = false
	if l.denseLen == 0 {
		l.chunkStart = p
	}
	l.denseBuf[l.denseLen] = l.nibble
	l.denseLen++
	if l.denseLen == denseBufSize {
		if err := l.flushDense(p); err != nil {
			return err
		}
	}
	return nil
}

func (l *Lexer) flushDense(end Pos) error {
	if l.denseLen == 0 {
		return nil
	}
	r := Range{Start: l.chunkStart, End: end}
	payload := l.denseBuf[:l.denseLen]
	if err := l.emit(EvDenseBytes, r, nil, payload); err != nil {
		return err
	}
	l.denseLen = 0
	return nil
}

func (l *Lexer) scanEscape(b byte, p Pos, dense bool) error {
	switch b {
	case 'n', 't', 'r', '"', '\\', '\'':
		if dense {
			l.mode = mDenseString
		} else {
			l.mode = mString
		}
		return nil
	case 'x':
		l.escDense = dense
		l.mode = mEscHex1
		return nil
	default:
		return l.fail(ErrBadEscape, p, errBadEscape)
	}
}

func (l *Lexer) scanEscHex(b byte, p Pos, first bool) error {
	v, ok := hexVal(b)
	if !ok {
		return l.fail(ErrBadEscape, p, errBadEscape)
	}
	if first {
		l.escVal = v << 4
		l.mode = mEscHex2
		return nil
	}
	l.escVal |= v
	if l.escDense {
		l.mode = mDenseString
		l.denseBuf[l.denseLen] = l.escVal
		l.denseLen++
		if l.denseLen == denseBufSize {
			return l.flushDense(p)
		}
	} else {
		l.mode = mString
	}
	return nil
}

func (l *Lexer) closeString(p Pos, dense bool) error {
	end := l.curPos()
	if dense {
		if l.hasNibble {
			return l.fail(ErrOddHex, p, errOddHex)
		}
		if err := l.flushDense(end); err != nil {
			return err
		}
		l.mode = mDefault
		return nil
	}

	r := Range{Start: l.strStart, End: end}
	l.mode = mDefault
	top := l.top()
	switch top.class {
	case fPending:
		if err := l.resolvePending(false); err != nil {
			return err
		}
		return nil
	case fDict:
		if top.flags&ffKeyAwait != 0 {
			top.flags &^= ffKeyAwait
			if err := l.emit(EvAttrValue, r, nil, nil); err != nil {
				return err
			}
		}
		return nil
	case fAngle, fParen, fSquare:
		return nil
	default:
		// A quoted op name in generic assembly form.
		if top.class == fRegion && top.sub == subNone {
			top.sub = subActive
			return l.emit(EvOpHeader, r, nil, nil)
		}
		return nil
	}
}
