package mlirstream

func (l *Lexer) handlePunct(b byte, p Pos) error {
	switch b {
	case '{':
		return l.openBrace(p)
	case '}':
		return l.closeBrace(p)
	case '(':
		return l.openParen(p)
	case ')':
		return l.closeParen(p)
	case '[':
		return l.push(frame{open: p, class: fSquare})
	case ']':
		return l.closeMatch(p, fSquare)
	case '<':
		return l.openAngle(p)
	case '>':
		return l.closeAngle(p)
	case '=':
		return l.handleEqual(p)
	case ',':
		return l.handleComma()
	case ':':
		return l.handleColon(p)
	case ';':
		return l.handleSemicolon()
	default:
		return l.fail(ErrIllegalIdent, p, errIllegalIdent)
	}
}

// openBrace distinguishes structural region braces from attribute dictionaries.
func (l *Lexer) openBrace(p Pos) error {
	top := l.top()
	switch top.class {
	case fDict, fPending, fParen, fSquare, fAngle:
		owner := l.enclosingRegion()
		return l.push(frame{open: p, class: fDict, dictOf: owner})
	}

	// Region or root frame: decide from the operation sub-state.
	if top.class == fRoot {
		return l.openRegion(p, subNone)
	}
	if top.sub == subBody {
		return l.push(frame{open: p, class: fPending, dictOf: l.depth - 1})
	}
	switch top.sub {
	case subActive:
		// Defer the decision until the first interior signal.
		return l.push(frame{open: p, class: fPending, dictOf: l.depth - 1})
	case subNone:
		// No active op: a bare region (nested module / attached region).
		return l.openRegion(p, subNone)
	default:
		return l.push(frame{open: p, class: fPending, dictOf: l.depth - 1})
	}
}

// resolvePending converts a deferred brace frame once its role is known.
// viaDict=true means an attribute '=' proved it is a dictionary; otherwise a
// structural token proved it is a region body.
func (l *Lexer) resolvePending(viaDict bool) error {
	f := l.top()
	if f.class != fPending {
		return nil
	}
	if viaDict {
		f.class = fDict
		return nil
	}
	f.class = fRegion
	if f.dictOf == 0 {
		f.sub = subNone
	} else {
		f.sub = subBody
		f.bodyOpen = true
	}
	return l.emit(EvRegionOpen, Range{Start: f.open, End: f.open.plus(1)}, nil, nil)
}

func (l *Lexer) enclosingRegion() int {
	for i := l.depth - 1; i >= 0; i-- {
		if l.frames[i].class == fRegion || l.frames[i].class == fRoot {
			return i
		}
	}
	return -1
}

func (l *Lexer) openRegion(p Pos, sub uint8) error {
	r := Range{Start: p, End: l.curPos()}
	if err := l.emit(EvRegionOpen, r, nil, nil); err != nil {
		return err
	}
	owner := -1
	for i := l.depth - 1; i >= 0; i-- {
		if l.frames[i].class == fRegion {
			owner = i
			break
		}
	}
	f := frame{open: p, class: fRegion, sub: sub, owner: owner}
	if sub == subBody {
		f.bodyOpen = true
	}
	if err := l.push(f); err != nil {
		return err
	}
	return nil
}

func (l *Lexer) closeBrace(p Pos) error {
	top := l.top()
	if top.class == fRoot {
		return l.fail(ErrMismatchedDelimiter, p, errMismatched)
	}
	if top.class == fPending {
		// No '=' appeared: an empty structural region body.
		if err := l.resolvePending(false); err != nil {
			return err
		}
	}
	if top.class == fDict {
		if top.flags&ffKeyAwait != 0 {
			return l.fail(ErrIllegalIdent, p, errIllegalIdent)
		}
		owner := top.dictOf
		l.pop()
		if owner >= 0 && l.frames[owner].class == fRegion && !l.frames[owner].bodyOpen {
			l.frames[owner].sub = subActive
		}
		return nil
	}
	if top.class != fRegion {
		return l.fail(ErrMismatchedDelimiter, p, errMismatched)
	}
	f := l.pop()
	if err := l.emit(EvRegionClose, l.rangeAt(p), nil, nil); err != nil {
		return err
	}
	// Closing an op body region terminates the owning op.
	if f.sub == subBody && f.owner >= 0 {
		l.frames[f.owner].sub = subNone
		l.frames[f.owner].flags &^= ffSigSeen
	}
	return nil
}

func (l *Lexer) openParen(p Pos) error {
	top := l.top()
	top.flags &^= ffCand
	top.flags &^= ffKeyAwait
	f := frame{open: p, class: fParen}
	if top.class == fRegion && top.sub == subActive {
		f.sigParen = true
	}
	return l.push(f)
}

func (l *Lexer) closeParen(p Pos) error {
	f := l.top()
	if f.class != fParen {
		return l.fail(ErrMismatchedDelimiter, p, errMismatched)
	}
	sig := f.sigParen
	l.pop()
	if sig {
		// Mark the owning region frame; intermediate frames are skipped.
		for i := l.depth - 1; i >= 0; i-- {
			if l.frames[i].class == fRegion || l.frames[i].class == fRoot {
				l.frames[i].flags |= ffSigSeen
				break
			}
		}
	}
	return nil
}

func (l *Lexer) openAngle(p Pos) error {
	f := frame{open: p, class: fAngle}
	if l.denseValue {
		f.flags |= ffDense
		l.denseValue = false
		if err := l.emit(EvDenseStart, l.rangeAt(p), nil, nil); err != nil {
			return err
		}
	}
	return l.push(f)
}

func (l *Lexer) closeAngle(p Pos) error {
	top := l.top()
	if top.class != fAngle {
		// '>' closing an arrow ("->") outside any angle frame is structural.
		return nil
	}
	dense := top.flags&ffDense != 0
	if err := l.closeMatch(p, fAngle); err != nil {
		return err
	}
	if dense {
		// The dense payload satisfies the pending attribute value position.
		for i := l.depth - 1; i >= 0; i-- {
			if l.frames[i].class == fDict {
				l.frames[i].flags &^= ffKeyAwait
				break
			}
		}
		if err := l.emit(EvDenseEnd, l.rangeAt(p), nil, nil); err != nil {
			return err
		}
	}
	return nil
}

func (l *Lexer) closeMatch(p Pos, want uint8) error {
	top := l.top()
	if top.class != want {
		return l.fail(ErrMismatchedDelimiter, p, errMismatched)
	}
	l.pop()
	// A composite literal (array, tuple, type expression) completes the
	// attribute value of the enclosing dictionary.
	if want == fSquare || want == fAngle || want == fParen {
		for i := l.depth - 1; i >= 0; i-- {
			if l.frames[i].class == fDict {
				l.frames[i].flags &^= ffKeyAwait
				break
			}
			if l.frames[i].class == fRegion {
				break
			}
		}
	}
	return nil
}

func (l *Lexer) handleEqual(p Pos) error {
	top := l.top()
	if top.class == fPending {
		if err := l.resolvePending(true); err != nil {
			return err
		}
		top = l.top()
	}
	if top.class != fDict || top.flags&ffCand == 0 {
		// '=' is structurally tolerated elsewhere (e.g. affine metadata).
		return nil
	}
	r := Range{Start: top.keyStart, End: p}
	text := l.tokBuf[:top.keyLen]
	if err := l.emit(EvAttrKey, r, text, nil); err != nil {
		return err
	}
	top.flags &^= ffCand
	top.flags |= ffKeyAwait
	top.attrSeen = true
	if top.dictOf >= 0 {
		l.frames[top.dictOf].attrSeen = true
	}
	return nil
}

func (l *Lexer) handleComma() error {
	top := l.top()
	top.flags &^= ffCand
	top.flags &^= ffKeyAwait
	return nil
}

func (l *Lexer) handleColon(p Pos) error {
	if l.blockOn {
		r := Range{Start: l.blockStart, End: l.curPos()}
		l.blockOn = false
		return l.emit(EvBlockEntry, r, nil, nil)
	}
	if top := l.top(); top.class == fRegion && top.bodyOpen {
		top.flags |= ffType
	} else if top.class != fRoot {
		for i := l.depth - 1; i >= 0; i-- {
			if l.frames[i].class == fRegion && l.frames[i].bodyOpen {
				l.frames[i].flags |= ffType
				break
			}
		}
	}
	return nil
}

func (l *Lexer) handleSemicolon() error {
	top := l.top()
	if top.class == fRegion {
		top.sub = subNone
	}
	top.flags &^= ffCand
	top.flags &^= ffKeyAwait
	return nil
}

// endActiveOp closes the statement-level operation when a newline separates
// statements. Body regions terminate their owning op via closeBrace instead.
func (l *Lexer) endActiveOp() {
	top := l.top()
	if top.class != fRegion {
		return
	}
	top.flags &^= ffType
	if top.sub != subActive {
		return
	}
	// Newlines inside a body region separate statements, not op definitions.
	if top.bodyOpen {
		top.sub = subBody
		top.flags &^= ffType
		return
	}
	top.sub = subNone
	top.flags &^= ffSigSeen
	top.flags &^= ffType
	top.attrSeen = false
}
