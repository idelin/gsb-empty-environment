package streamlex

// sExprHead scans the head of a ${...} or %{...} frame. For directives it
// collects the leading keywords (if / for / else / else if / endif / endfor);
// for interpolations the first non-space byte immediately leaves the head.
func (l *Lexer) sExprHead(c byte, f *frame) {
	switch {
	case isSpace(c) || c == '\n':
		// allow "else if": after kw1 is complete, a separator enables kw2
		if f.kind == fDirect && l.kw1Len > 0 && !l.hasKw2 &&
			equalBytes(l.kw1[:], l.kw1Len, "else") {
			l.hasKw2 = true
		}
	case c == '~':
		f.trimLeft = true
		l.state = stExprHeadTilde
		l.emitTemplateStart(f)
	case isWordStart(c) && f.kind == fDirect:
		l.emitTemplateStart(f)
		if !l.hasKw2 {
			l.kw1[l.kw1Len] = c
			l.kw1Len++
		} else if l.kw2Len < len(l.kw2) {
			l.kw2[l.kw2Len] = c
			l.kw2Len++
		}
		l.state = stExprGap
	case c == '}':
		l.emitTemplateStart(f)
		l.finishExpression(f)
	case c == '/':
		l.emitTemplateStart(f)
		l.enterCommentPendingSlash()
	case c == '#':
		l.emitTemplateStart(f)
		l.enterLineComment(l.prevPos())
	case c == '"':
		l.emitTemplateStart(f)
		l.startNestedString(f)
	case c == '<':
		l.emitTemplateStart(f)
		l.state = stHeredocOpener
	default:
		l.emitTemplateStart(f)
		if f.kind == fDirect {
			l.fail(l.curPos(), "expected a directive keyword after %{")
			return
		}
		l.state = stExprGap
		l.redispatch(c)
	}
}

func (l *Lexer) sExprHeadTilde(c byte, f *frame) {
	switch {
	case isSpace(c) || c == '\n':
		// trim-left marker consumed; continue with the expression body
		l.state = stExprGap
		l.emitTemplateStart(f)
	case c == '/':
		l.enterCommentPendingSlash()
	case c == '#':
		l.enterLineComment(l.prevPos())
	case c == '}':
		l.emitTemplateStart(f)
		l.finishExpression(f)
	default:
		l.state = stExprGap
		l.emitTemplateStart(f)
		l.redispatch(c)
	}
}

// enterCommentPendingSlash shares the slash-pending entry while remembering the
// state to restore once the comment terminates.
func (l *Lexer) enterCommentPendingSlash() {
	l.enterSlash()
}

// sExprGap scans an expression body: object braces, brackets, strings,
// heredocs, nested templates, comments and the closing delimiter.
func (l *Lexer) sExprGap(c byte, f *frame) {
	switch {
	case isSpace(c) || c == '\n':
		// a separator terminates whichever head keyword was accumulating
		if f.kind == fDirect && l.kw1Len > 0 && !l.hasKw2 {
			l.headSep = true
		} else if l.hasKw2 && l.kw2Len > 0 {
			l.headSep = true
		}
	case c == '~':
		f.trimRight = true
		l.state = stExprTilde
	case c == '}':
		if f.braceDepth > 0 {
			f.braceDepth--
			return
		}
		l.finishExpression(f)
	case c == '{':
		f.braceDepth++
	case c == '[' || c == '(':
		l.pushBracket(c)
	case c == ']' || c == ')':
		l.popBracket(c)
	case c == '"':
		l.startNestedString(f)
	case c == '<':
		l.state = stHeredocOpener
	case c == '/':
		l.enterCommentPendingSlash()
	case c == '#':
		l.enterLineComment(l.prevPos())
	case isWordStart(c):
		l.extendKeyword(c)
	case c == '$':
		// a lone '$' is only valid as part of '${', handled by the pending
		// state in template bodies; inside an expression it is a syntax error
		l.state = stStringDollar
	case c == '%':
		l.state = stPctPending
	default:
		// operators, punctuation and numeric literals pass through
	}
}

func (l *Lexer) sExprTilde(c byte, f *frame) {
	switch {
	case isSpace(c) || c == '\n':
	case c == '}':
		if f.braceDepth > 0 {
			f.braceDepth--
			l.state = stExprGap
			return
		}
		l.finishExpression(f)
	case c == '/':
		l.enterCommentPendingSlash()
	case c == '#':
		l.enterLineComment(l.prevPos())
	default:
		l.fail(l.curPos(), "expected '}' after '~' trim marker")
	}
}

// extendKeyword accumulates directive head keywords. The first word fills
// kw1; once a space separates another word it fills kw2 (else if). Any later
// word is part of the directive expression and ignored by the lexer.
func (l *Lexer) extendKeyword(c byte) {
	if l.frames[l.frameN-1].kind != fDirect {
		return
	}
	if !l.hasKw2 {
		// still accumulating the first keyword (if/for/else/endif/...)
		if !l.headSep && l.kw1Len < len(l.kw1) {
			l.kw1[l.kw1Len] = c
			l.kw1Len++
		}
		return
	}
	if !l.headSep && l.kw2Len < len(l.kw2) {
		l.kw2[l.kw2Len] = c
		l.kw2Len++
	}
}

// startNestedString opens a string frame whose parent is an expression.
func (l *Lexer) startNestedString(parent *frame) {
	open := l.prevPos()
	f := l.pushFrame(fString, open, stExprGap)
	if f == nil {
		return
	}
	l.emit(Event{Kind: EvStringOpen, Begin: open, End: l.curPos()})
	l.state = stString
}

// finishExpression closes an interpolation or directive frame.
func (l *Lexer) finishExpression(f *frame) {
	closePos := l.prevPos()
	end := l.curPos()
	if f.kind == fInterp {
		ev := Event{Kind: EvInterpEnd, Begin: closePos, End: end}
		if f.trimRight {
			ev.Flags |= FlagTrimRight
		}
		l.emit(ev)
		l.popFrame()
		l.restoreAfterFrame(f.resume)
		return
	}
	l.finishDirective(f, closePos, end)
}

func (l *Lexer) finishDirective(f *frame, closePos, end Pos) {
	dir, errMsg := classifyKeyword(l.kw1[:], l.kw1Len, l.kw2[:], l.kw2Len)
	if errMsg != "" {
		l.fail(f.openPos, errMsg)
		return
	}

	// emit the deferred opener now that keyword and trim flags are resolved
	if !l.startEmitted {
		flags := EventFlags(0)
		if f.trimLeft {
			flags |= FlagTrimLeft
		}
		if f.trimRight {
			flags |= FlagTrimRight
		}
		l.emit(Event{
			Kind:      EvDirectiveStart,
			Directive: dir,
			Flags:     flags,
			Begin:     f.openPos,
			End:       end,
		})
		l.startEmitted = true
	}

	switch dir {
	case DirIf, DirFor:
		l.pushDirective(dir, f.openPos)
	case DirEndIf:
		l.popDirective(DirIf, f.openPos)
		if l.err == nil {
			l.emitEndDirective(DirIf, closePos, end, f)
		}
	case DirEndFor:
		l.popDirective(DirFor, f.openPos)
		if l.err == nil {
			l.emitEndDirective(DirFor, closePos, end, f)
		}
	case DirElse, DirElseIf:
		if l.topDirective() != DirIf {
			l.fail(f.openPos, "else/else-if directive without an open if")
			return
		}
		l.emitEndDirective(DirIf, closePos, end, f)
		if dir == DirElseIf {
			l.pushDirective(DirIf, f.openPos)
		}
	}

	l.popFrame()
	l.restoreAfterFrame(f.resume)
}

func (l *Lexer) emitEndDirective(d Directive, begin, end Pos, f *frame) {
	flags := EventFlags(0)
	if f.trimRight {
		flags |= FlagTrimRight
	}
	l.emit(Event{
		Kind:      EvDirectiveEnd,
		Directive: d,
		Flags:     flags,
		Begin:     begin,
		End:       end,
	})
}

func (l *Lexer) pushDirective(d Directive, p Pos) {
	if l.dirCnt >= maxDirectives {
		l.fail(p, "directive nesting too deep")
		return
	}
	l.dirStack[l.dirCnt] = d
	l.dirCnt++
}

func (l *Lexer) topDirective() Directive {
	if l.dirCnt == 0 {
		return DirNone
	}
	return l.dirStack[l.dirCnt-1]
}

func (l *Lexer) popDirective(want Directive, p Pos) {
	if l.dirCnt == 0 {
		l.fail(p, "directive mismatch: no open control directive")
		return
	}
	top := l.dirStack[l.dirCnt-1]
	if top != want {
		l.fail(p, "directive mismatch: expected end of "+want.String())
		return
	}
	l.dirCnt--
}
