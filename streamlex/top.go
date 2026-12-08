package streamlex

// step consumes one byte and runs the state transition for the current state.
func (l *Lexer) step(c byte) {
	// Normalize CRLF and bare CR into a single logical newline. The CR advances
	// offset/column now; the synthetic newline is deferred to the next step so
	// the following LF (if any) can be folded into the same line transition.
	if c == '\r' {
		l.off++
		l.col++
		l.pendingCR = true
		return
	}
	if l.pendingCR {
		l.pendingCR = false
		if c == '\n' {
			// CRLF: the CR already advanced the offset; only move the line
			l.line++
			l.col = 1
			l.lineOff = l.off
			l.stepState('\n')
			return
		}
		// bare CR: synthesize a newline and defer the real current byte
		l.line++
		l.col = 1
		l.lineOff = l.off
		l.stepState('\n')
		if l.err != nil {
			return
		}
		l.advance(c)
		l.stepState(c)
		return
	}

	l.advance(c)
	l.stepState(c)
}

// stepState runs the state machine for an already position-advanced byte.
func (l *Lexer) stepState(c byte) {
	if l.frameN > 0 {
		l.stepFrame(c)
		return
	}

	switch l.state {
	case stLine:
		l.sLine(c)
	case stGap, stTopValue:
		l.sGap(c)
	case stWord, stLabelWord:
		l.sWord(c)
	case stAfterIdent:
		l.sAfterIdent(c)
	case stGapHdr:
		l.sGapHdr(c)
	case stLineComment:
		l.sLineComment(c)
	case stBlockComment:
		l.sBlockComment(c)
	case stBlockCommentStar:
		l.sBlockCommentStar(c)
	case stSlashPending:
		l.sSlashPending(c)
	case stHeredocOpener:
		l.sHeredocOpener(c)
	case stHeredocMarker:
		l.sHeredocMarker(c)
	default:
		l.fail(l.curPos(), "internal: invalid top-level state")
	}
}

// redispatch re-runs the current (newly set) state for the same byte without
// moving position counters again. Used when a state recognizes the byte as
// belonging to a successor state (e.g. '$' then '{').
func (l *Lexer) redispatch(c byte) {
	l.stepState(c)
}

// enterLineComment starts a // or # line comment at the given position.
func (l *Lexer) enterLineComment(begin Pos) {
	l.commentBegin = begin
	if !l.commentResumeSet {
		// '#' entry: resume the state that opened the comment
		l.commentResume = l.state
		l.commentResumeSet = true
	}
	l.state = stLineComment
}

// enterBlockComment starts a /* block comment at the given position.
func (l *Lexer) enterBlockComment(begin Pos) {
	l.commentBegin = begin
	if !l.commentResumeSet {
		l.commentResume = l.state
		l.commentResumeSet = true
	}
	l.state = stBlockComment
}

// sLine handles the first bytes of a physical top-level line.
func (l *Lexer) sLine(c byte) {
	switch {
	case c == '\n':
		l.indent = 0
		l.indented = false
	case isSpace(c):
		if !l.indented {
			l.indent++
		}
	case c == '}':
		l.closeBlock()
		// closeBlock resets to stLine
	case c == '"':
		l.indented = true
		l.startString()
	case c == '<':
		l.indented = true
		l.state = stHeredocOpener
	case isWordStart(c):
		l.indented = true
		l.wordBegin = l.prevPos()
		l.wordIsValue = false
		if !l.appendWork(c) {
			return
		}
		l.state = stWord
	case c == '/':
		l.indented = true
		l.enterSlash()
	case c == '#':
		l.indented = true
		l.enterLineComment(l.prevPos())
	default:
		l.fail(l.curPos(), "unexpected character at top level")
	}
}

// sGap handles whitespace and continuation between top-level tokens.
func (l *Lexer) sGap(c byte) {
	switch {
	case isSpace(c):
	case c == '\n':
		if !l.topVal || l.bracketCnt > 0 {
			return
		}
		// newline terminates an attribute value that had no open bracket
		l.topVal = false
		l.state = stLine
		l.indent = 0
		l.indented = false
	case c == '/':
		l.enterSlash()
	case c == '#':
		l.enterLineComment(l.prevPos())
	case c == '"':
		l.startString()
	case c == '<':
		l.state = stHeredocOpener
	case isWordStart(c):
		l.wordBegin = l.prevPos()
		l.wordIsValue = l.topVal
		if !l.appendWork(c) {
			return
		}
		l.state = stWord
	case c >= '0' && c <= '9':
		l.wordBegin = l.prevPos()
		l.wordIsValue = true
		if !l.appendWork(c) {
			return
		}
		l.state = stWord
	case c == '-' || c == '+' || c == '.':
		l.wordBegin = l.prevPos()
		l.wordIsValue = true
		if !l.appendWork(c) {
			return
		}
		l.state = stWord
	case c == '[' || c == '{' || c == '(':
		l.pushBracket(c)
		l.topVal = true
		l.state = stTopValue
	case c == ']' || c == '}' || c == ')':
		l.popBracket(c)
	case c == ',':
		// element separator inside a composite value
	default:
		l.fail(l.curPos(), "unexpected character in top-level value")
	}
}

// sWord accumulates a bare word and dispatches it when terminated.
func (l *Lexer) sWord(c byte) {
	if isWordChar(c) {
		if !l.appendWork(c) {
			return
		}
		return
	}
	word := l.work[:l.workLen]
	begin := l.wordBegin
	end := l.prevPos()
	if l.state == stLabelWord {
		l.recordLabel(word, begin, end, false)
		l.workLen = 0
		l.state = stGapHdr
		l.redispatch(c)
		return
	}
	if l.wordIsValue {
		l.emit(Event{Kind: EvLiteral, Begin: begin, End: end, Text: l.work[:l.workLen]})
		l.workLen = 0
		l.state = stTopValue
		l.redispatch(c)
		return
	}
	// Identifier at statement start: remember it as the pending header name.
	l.storeName(word, begin)
	l.workLen = 0
	l.headerOpen = true
	l.state = stAfterIdent
	l.redispatch(c)
}

// sAfterIdent decides whether the just-finished identifier starts a block
// header or an attribute assignment.
func (l *Lexer) sAfterIdent(c byte) {
	switch {
	case isSpace(c):
		// remain in stAfterIdent; the first non-space byte decides block vs
		// attribute, so "name = v" and "name label {" both resolve correctly
	case c == '=':
		l.emitKey()
		l.headerOpen = false
		l.topVal = true
		l.state = stGap
	case c == '{':
		l.openBlock()
	case c == '"':
		// quoted block label
		l.state = stGapHdr
		l.startLabelString()
	case isWordStart(c):
		// bare block label: accumulate it like a label word
		l.state = stGapHdr
		l.wordBegin = l.prevPos()
		if !l.appendWork(c) {
			return
		}
		l.state = stLabelWord
	case c == '\n':
		l.fail(l.curPos(), "newline in block header before '{' or '='")
	case c == '/':
		l.enterSlash()
	case c == '#':
		l.enterLineComment(l.prevPos())
	default:
		l.fail(l.curPos(), "expected block label, '=' or '{' after identifier")
	}
}

// sGapHdr handles the gap between block name, labels and the opening brace.
func (l *Lexer) sGapHdr(c byte) {
	// terminating bytes arrive as ordinary state dispatches; nothing extra
	l.stepGapHdrChar(c)
}

func (l *Lexer) stepGapHdrChar(c byte) {
	switch {
	case isSpace(c):
	case c == '"':
		l.startLabelString()
	case isWordStart(c):
		l.wordBegin = l.prevPos()
		if !l.appendWork(c) {
			return
		}
		l.state = stLabelWord
	case c == '{':
		l.openBlock()
		l.state = stLine
		l.indent = 0
		l.indented = false
	case c == '=':
		l.fail(l.curPos(), "unexpected '=' in block header")
	case c == '\n':
		l.fail(l.curPos(), "newline in block header before '{'")
	case c == '/':
		l.enterSlash()
	case c == '#':
		l.enterLineComment(l.prevPos())
	default:
		l.fail(l.curPos(), "unexpected character in block header")
	}
}

func (l *Lexer) sSlashPending(c byte) {
	switch c {
	case '/':
		l.enterLineComment(l.prevPos())
	case '*':
		l.enterBlockComment(l.prevPos())
	default:
		l.fail(l.curPos(), "lone '/' is not a valid token")
	}
}

// enterSlash records the state to resume after a // or /* comment and moves
// to the one-byte slash-pending state.
func (l *Lexer) enterSlash() {
	// capture the caller state before moving into the pending state
	if !l.commentResumeSet {
		l.commentResume = l.state
		l.commentResumeSet = true
	}
	l.state = stSlashPending
}

func (l *Lexer) sLineComment(c byte) {
	if c == '\n' {
		end := l.prevPos()
		l.emitComment(end)
		l.resumeAfterComment()
		return
	}
	if !l.appendWork(c) {
		return
	}
}

func (l *Lexer) sBlockComment(c byte) {
	if c == '*' {
		l.state = stBlockCommentStar
		return
	}
	if !l.appendWork(c) {
		return
	}
}

func (l *Lexer) sBlockCommentStar(c byte) {
	if c == '/' {
		end := l.curPos()
		l.emitComment(end)
		l.resumeAfterComment()
		return
	}
	// the earlier '*' was ordinary content
	if !l.appendWork('*') {
		return
	}
	l.state = stBlockComment
	if c == '*' {
		l.state = stBlockCommentStar
		return
	}
	if !l.appendWork(c) {
		return
	}
}

// resumeAfterComment restores the machine state once a comment ends.
func (l *Lexer) resumeAfterComment() {
	l.workLen = 0
	resume := l.commentResume
	l.commentResume = 0
	l.commentResumeSet = false
	if resume == 0 {
		if l.frameN > 0 {
			resume = stExprGap
		} else {
			resume = stLine
		}
	}
	l.state = resume
}

func (l *Lexer) emitComment(end Pos) {
	l.emit(Event{
		Kind:  EvComment,
		Begin: l.commentBegin,
		End:   end,
		Text:  l.work[:l.workLen],
	})
}

// storeName copies a header identifier into the fixed name buffer.
func (l *Lexer) storeName(word []byte, begin Pos) {
	if len(word) > nameBufSize {
		l.fail(begin, "identifier longer than internal name buffer")
		return
	}
	l.nameLen = copy(l.nameBuf[:], word)
	l.nameBegin = begin
}

func (l *Lexer) emitKey() {
	l.emit(Event{
		Kind:  EvKey,
		Begin: l.nameBegin,
		End:   Pos{Offset: l.nameBegin.Offset + l.nameLen, Line: l.nameBegin.Line, Column: l.nameBegin.Column + l.nameLen},
		Text:  l.nameBuf[:l.nameLen],
	})
}

func (l *Lexer) openBlock() {
	if l.blockCnt >= maxBlocks {
		l.fail(l.curPos(), "block nesting too deep")
		return
	}
	b := &l.blocks[l.blockCnt]
	b.nameLen = l.nameLen
	copy(b.name[:], l.nameBuf[:l.nameLen])
	b.openPos = l.nameBegin
	b.indent = l.indent
	b.labelCnt = l.labelCnt
	openEnd := l.curPos()
	l.emit(Event{
		Kind:  EvBlockOpen,
		Begin: l.nameBegin,
		End:   openEnd,
		Text:  b.name[:b.nameLen],
	})
	l.blockCnt++
	// labels are consumed; clear label scratch for the next header
	l.labelCnt = 0
	l.labelLen = 0
	l.headerOpen = false
	l.topVal = false
	l.state = stLine
	l.indent = 0
	l.indented = false
}

func (l *Lexer) closeBlock() {
	if l.blockCnt == 0 {
		l.fail(l.curPos(), "unexpected '}' with no open block")
		return
	}
	b := &l.blocks[l.blockCnt-1]
	l.emit(Event{
		Kind:  EvBlockClose,
		Begin: l.prevPos(),
		End:   l.curPos(),
	})
	_ = b
	l.blockCnt--
	l.topVal = false
	l.headerOpen = false
	l.bracketCnt = 0
	l.state = stLine
	l.indent = 0
	l.indented = false
}

func (l *Lexer) pushBracket(open byte) {
	if l.bracketCnt >= maxBlocks {
		l.fail(l.curPos(), "bracket nesting too deep")
		return
	}
	l.brackets[l.bracketCnt] = open
	l.bracketCnt++
}

func (l *Lexer) popBracket(close byte) {
	if l.bracketCnt == 0 {
		l.fail(l.curPos(), "unexpected closing bracket")
		return
	}
	open := l.brackets[l.bracketCnt-1]
	want := matching(open)
	if want != close {
		l.fail(l.curPos(), "mismatched closing bracket")
		return
	}
	l.bracketCnt--
}

func matching(open byte) byte {
	switch open {
	case '[':
		return ']'
	case '{':
		return '}'
	case '(':
		return ')'
	default:
		return 0
	}
}
