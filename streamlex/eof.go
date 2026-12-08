package streamlex

// eof validates terminal state once the whole stream has been delivered.
func (l *Lexer) eof() error {
	// flush a trailing bare CR as a synthetic newline
	if l.pendingCR {
		l.pendingCR = false
		l.line++
		l.col = 1
		l.lineOff = l.off
		l.stepState('\n')
		if l.err != nil {
			return l.err
		}
	}

	switch l.state {
	case stLineComment:
		// line comments are implicitly closed by EOF; emit the remainder
		l.emitComment(l.curPos())
	case stBlockComment, stBlockCommentStar:
		return l.fail(l.commentBegin, "unterminated block comment")
	case stSlashPending:
		return l.fail(l.prevPos(), "unterminated comment opener")
	}

	if l.frameN > 0 {
		f := l.top()
		switch f.kind {
		case fString, fLabelString:
			return l.fail(f.openPos, "unterminated string: missing closing quote")
		case fHeredoc:
			return l.fail(f.openPos, "unterminated heredoc: missing closing marker")
		case fInterp:
			return l.fail(f.openPos, "unterminated interpolation: missing '}'")
		case fDirect:
			return l.fail(f.openPos, "unterminated directive: missing '}'")
		}
	}
	if l.pendingLowSurrogate {
		return l.fail(l.surrPos, "high surrogate escape not followed by a low surrogate")
	}

	switch l.state {
	case stEscape, stEscHex, stEscU, stEscBigU:
		return l.fail(l.escBegin, "unterminated escape sequence at end of input")
	case stEscSurrogate:
		return l.fail(l.surrPos, "high surrogate escape not followed by a low surrogate")
	case stHeredocOpener, stHeredocMarker:
		if l.frameN > 0 {
			return l.fail(l.top().openPos, "unterminated heredoc opener line")
		}
	}

	if l.dirCnt > 0 {
		d := l.dirStack[l.dirCnt-1]
		return l.fail(l.curPos(), "unclosed "+d.String()+" directive at end of input")
	}
	if l.blockCnt > 0 {
		b := &l.blocks[l.blockCnt-1]
		return l.fail(b.openPos, "unclosed block at end of input")
	}
	if l.bracketCnt > 0 {
		return l.fail(l.curPos(), "unclosed bracket at end of input")
	}
	if l.headerOpen {
		return l.fail(l.nameBegin, "incomplete block header at end of input")
	}
	return nil
}
