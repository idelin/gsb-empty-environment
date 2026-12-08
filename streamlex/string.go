package streamlex

// startString opens a double quoted string at the previous byte.
func (l *Lexer) startString() {
	open := l.prevPos()
	resume := stGap
	if l.headerOpen {
		resume = stAfterIdent
	}
	if l.topVal {
		resume = stTopValue
	}
	f := l.pushFrame(fString, open, resume)
	if f == nil {
		return
	}
	l.emit(Event{Kind: EvStringOpen, Begin: open, End: l.curPos()})
	l.state = stString
}

// stepFrame dispatches bytes consumed while the recursive frame stack is
// non-empty. String/heredoc/template states live entirely inside the frame
// machinery so nested ${...}/%{...} restore the exact parent state.
func (l *Lexer) stepFrame(c byte) {
	f := l.top()
	switch l.state {
	case stString:
		l.sString(c, f)
	case stStringDollar:
		l.sStringDollar(c, f)
	case stPctPending:
		l.sPctPending(c, f)
	case stDblDollar:
		l.sDblDollar(c, f)
	case stDblPct:
		l.sDblPct(c, f)
	case stEscape, stEscHex, stEscU, stEscBigU:
		l.sEscape(c, f)
	case stHeredocOpener:
		l.sHeredocOpener(c)
	case stHeredocMarker:
		l.sHeredocMarker(c)
	case stHeredocBody:
		l.sHeredocBody(c, f)
	case stExprHead:
		l.sExprHead(c, f)
	case stExprHeadTilde:
		l.sExprHeadTilde(c, f)
	case stExprGap:
		l.sExprGap(c, f)
	case stExprTilde:
		l.sExprTilde(c, f)
	case stLineComment, stBlockComment, stBlockCommentStar:
		// comments are legal inside expressions; the top-level handlers work
		// because comments never touch the frame stack
		l.stepCommentInFrame(c)
	default:
		l.fail(l.curPos(), "internal: invalid frame state")
	}
}

// stepCommentInFrame drives comment states while a frame is open. The comment
// handlers are frame-agnostic; resumeAfterComment restores the saved state.
func (l *Lexer) stepCommentInFrame(c byte) {
	switch l.state {
	case stLineComment:
		l.sLineComment(c)
	case stBlockComment:
		l.sBlockComment(c)
	case stBlockCommentStar:
		l.sBlockCommentStar(c)
	}
}

// writeBody appends a decoded body byte to the active frame's segment.
func (l *Lexer) writeBody(f *frame, c byte, p Pos) bool {
	if f.kind == fLabelString {
		if l.labelLen >= labelBufSize {
			l.fail(p, "label longer than internal label buffer")
			return false
		}
		l.labelBuf[l.labelLen] = c
		l.labelLen++
		return true
	}
	l.beginSegment(f, p)
	return l.appendWork(c)
}

// writeRune UTF-8 encodes r into the active frame's segment.
func (l *Lexer) writeRune(f *frame, r rune, p Pos) bool {
	var tmp [4]byte
	n := encodeUTF8(tmp[:], r)
	for i := 0; i < n; i++ {
		if !l.writeBody(f, tmp[i], p) {
			return false
		}
	}
	return true
}

func encodeUTF8(b []byte, r rune) int {
	switch {
	case r < 0x80:
		b[0] = byte(r)
		return 1
	case r < 0x800:
		b[0] = byte(0xC0 | (r >> 6))
		b[1] = byte(0x80 | (r & 0x3F))
		return 2
	case r < 0x10000:
		b[0] = byte(0xE0 | (r >> 12))
		b[1] = byte(0x80 | ((r >> 6) & 0x3F))
		b[2] = byte(0x80 | (r & 0x3F))
		return 3
	default:
		b[0] = byte(0xF0 | (r >> 18))
		b[1] = byte(0x80 | ((r >> 12) & 0x3F))
		b[2] = byte(0x80 | ((r >> 6) & 0x3F))
		b[3] = byte(0x80 | (r & 0x3F))
		return 4
	}
}

func (l *Lexer) sString(c byte, f *frame) {
	switch c {
	case '"':
		l.closeString(f)
	case '\\':
		if l.pendingLowSurrogate {
			// start the required low surrogate escape
			l.escBegin = l.prevPos()
			l.escKind = stEscape
			l.state = stEscape
			return
		}
		l.escBegin = l.prevPos()
		l.escKind = stEscape
		l.state = stEscape
	case '$':
		if l.pendingLowSurrogate {
			l.fail(l.surrPos, "high surrogate escape not followed by a low surrogate")
			return
		}
		l.state = stStringDollar
	case '%':
		if l.pendingLowSurrogate {
			l.fail(l.surrPos, "high surrogate escape not followed by a low surrogate")
			return
		}
		l.state = stPctPending
	case '\n':
		l.fail(f.openPos, "unterminated string (newline before closing quote)")
	default:
		if l.pendingLowSurrogate {
			l.fail(l.surrPos, "high surrogate escape not followed by a low surrogate")
			return
		}
		if !l.writeBody(f, c, l.prevPos()) {
			return
		}
	}
}

func (l *Lexer) closeString(f *frame) {
	closePos := l.prevPos()
	if l.pendingLowSurrogate {
		l.fail(l.surrPos, "high surrogate escape not followed by a low surrogate")
		return
	}
	if f.kind == fLabelString {
		l.finishLabelString(closePos)
		return
	}
	l.flushSegment(f, closePos)
	if !f.segOpen {
		// ensure an empty string still yields an empty literal event once:
		// segOpen is false both before any content and after a flush; track
		// with a dedicated marker on the frame.
	}
	l.emit(Event{Kind: EvStringClose, Begin: closePos, End: l.curPos()})
	resume := f.resume
	l.popFrame()
	l.restoreAfterFrame(resume)
}

// restoreAfterFrame sets the top-level state after a frame closes.
func (l *Lexer) restoreAfterFrame(resume lexState) {
	if l.frameN > 0 {
		parent := l.top()
		l.state = parent.resume
		// parent template body state is encoded via the parent frame kind
		switch parent.kind {
		case fString, fLabelString:
			l.state = stString
		case fHeredoc:
			l.state = stHeredocBody
		case fInterp, fDirect:
			l.state = stExprGap
		}
		return
	}
	l.state = resume
}

func (l *Lexer) sStringDollar(c byte, f *frame) {
	switch c {
	case '{':
		// flush any literal segment before the interpolation interval
		if f.kind != fLabelString {
			l.flushSegment(f, l.prevPos())
		}
		open := Pos{Offset: l.off - 2, Line: l.line, Column: l.col - 2}
		l.openTemplate(fInterp, open, false)
	case '$':
		l.state = stDblDollar
	default:
		// the earlier '$' was literal content
		if !l.writeBody(f, '$', l.prevPos()) {
			return
		}
		l.state = stString
		l.redispatch(c)
	}
}

func (l *Lexer) sDblDollar(c byte, f *frame) {
	switch c {
	case '{':
		// $${ is an escaped literal ${
		if !l.writeBody(f, '$', l.prevPos()) {
			return
		}
		if !l.writeBody(f, '{', l.prevPos()) {
			return
		}
		l.state = stString
	default:
		// '$$' followed by anything else is two literal dollar signs
		if !l.writeBody(f, '$', l.prevPos()) {
			return
		}
		if !l.writeBody(f, '$', l.prevPos()) {
			return
		}
		l.state = stString
		l.redispatch(c)
	}
}

func (l *Lexer) sPctPending(c byte, f *frame) {
	switch c {
	case '{':
		if f.kind == fLabelString {
			l.fail(l.prevPos(), "directives are not allowed in block labels")
			return
		}
		if f.kind != fLabelString {
			l.flushSegment(f, l.prevPos())
		}
		open := Pos{Offset: l.off - 2, Line: l.line, Column: l.col - 2}
		l.openTemplate(fDirect, open, false)
	case '%':
		l.state = stDblPct
	default:
		if !l.writeBody(f, '%', l.prevPos()) {
			return
		}
		l.state = stString
		l.redispatch(c)
	}
}

func (l *Lexer) sDblPct(c byte, f *frame) {
	switch c {
	case '{':
		if !l.writeBody(f, '%', l.prevPos()) {
			return
		}
		if !l.writeBody(f, '{', l.prevPos()) {
			return
		}
		l.state = stString
	default:
		if !l.writeBody(f, '%', l.prevPos()) {
			return
		}
		if !l.writeBody(f, '%', l.prevPos()) {
			return
		}
		l.state = stString
		l.redispatch(c)
	}
}

// openTemplate pushes an interpolation/directive frame and emits its opener.
func (l *Lexer) openTemplate(kind frameKind, open Pos, trimLeft bool) {
	resume := stString
	if l.frameN > 0 {
		switch l.top().kind {
		case fHeredoc:
			resume = stHeredocBody
		case fString:
			resume = stString
		case fInterp, fDirect:
			resume = stExprGap
		}
	}
	f := l.pushFrame(kind, open, resume)
	if f == nil {
		return
	}
	f.trimLeft = trimLeft
	l.kw1Len = 0
	l.kw2Len = 0
	l.hasKw2 = false
	l.headSep = false
	l.state = stExprHead
	l.startEmitted = false
}

// emitTemplateStart dispatches the deferred opener event once the optional
// left trim marker has been resolved. Begin/End still cover the raw delimiter.
func (l *Lexer) emitTemplateStart(f *frame) {
	if l.startEmitted {
		return
	}
	l.startEmitted = true
	ev := Event{Begin: f.openPos, End: l.curPos()}
	if f.kind == fInterp {
		ev.Kind = EvInterpStart
	} else {
		ev.Kind = EvDirectiveStart
	}
	if f.trimLeft {
		ev.Flags |= FlagTrimLeft
	}
	l.emit(ev)
}
