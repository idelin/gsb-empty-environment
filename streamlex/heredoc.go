package streamlex

// sHeredocOpener handles bytes immediately after the leading '<'.
func (l *Lexer) sHeredocOpener(c byte) {
	switch c {
	case '<':
		// second '<' consumed; wait for optional '-'
		l.heredocIndent = false
	case '-':
		l.heredocIndent = true
	default:
		if isWordStart(c) {
			l.startHeredocMarker(c)
			return
		}
		l.fail(l.curPos(), "expected '<' or marker identifier after '<'")
	}
}

// startHeredocMarker begins reading the marker identifier and creates the
// heredoc frame up front so its marker buffer is owned by the frame.
func (l *Lexer) startHeredocMarker(first byte) {
	open := Pos{Offset: l.off - 2, Line: l.line, Column: l.col - 2}
	f := l.pushFrame(fHeredoc, open, stLine)
	if f == nil {
		return
	}
	f.stripIndent = l.indent
	f.atLineStart = true
	f.marker[0] = first
	f.markerLen = 1
	l.state = stHeredocMarker
}

func (l *Lexer) sHeredocMarker(c byte) {
	f := l.top()
	switch {
	case isWordChar(c):
		if f.markerLen >= markerBufSize {
			l.fail(l.curPos(), "heredoc marker longer than internal marker buffer")
			return
		}
		f.marker[f.markerLen] = c
		f.markerLen++
	case isSpace(c):
		// trailing spaces before the required newline
	case c == '\n':
		l.finishHeredocOpener(f)
	default:
		l.fail(l.curPos(), "invalid character in heredoc opener line")
	}
}

func (l *Lexer) finishHeredocOpener(f *frame) {
	if f.markerLen == 0 {
		l.fail(f.openPos, "empty heredoc marker")
		return
	}
	flags := EventFlags(0)
	if l.heredocIndent {
		flags |= FlagHeredocIndent
	}
	// end position excludes the terminating newline
	end := l.prevPos()
	l.emit(Event{
		Kind:  EvHeredocOpen,
		Flags: flags,
		Begin: f.openPos,
		End:   end,
		Text:  f.marker[:f.markerLen],
	})
	l.workLen = 0
	l.lineLen = 0
	f.atLineStart = true
	f.lineIndent = 0
	l.state = stHeredocBody
}

// sHeredocBody processes one byte of heredoc content.
func (l *Lexer) sHeredocBody(c byte, f *frame) {
	switch {
	case c == '\n':
		l.handleHeredocNewline(f)
	case f.atLineStart:
		l.handleHeredocLineStart(c, f)
	default:
		switch c {
		case '$':
			l.state = stStringDollar
		case '%':
			l.state = stPctPending
		default:
			l.bufHeredocByte(f, c)
		}
	}
}

// bufHeredocByte appends a content byte. A potential marker line is kept in
// lineBuf until the newline resolves it; confirmed content is streamed out.
func (l *Lexer) bufHeredocByte(f *frame, c byte) {
	if l.heredocCandidate {
		if l.lineLen >= len(l.lineBuf) {
			l.fail(l.curPos(), "heredoc line longer than internal line buffer")
			return
		}
		l.lineBuf[l.lineLen] = c
		l.lineLen++
		return
	}
	if !l.writeBody(f, c, l.prevPos()) {
		return
	}
}

// handleHeredocLineStart deals with indentation and marker recognition at the
// first byte of a heredoc line.
func (l *Lexer) handleHeredocLineStart(c byte, f *frame) {
	if isSpace(c) {
		f.lineIndent++
		if l.lineLen >= len(l.lineBuf) {
			l.fail(l.curPos(), "heredoc line longer than internal line buffer")
			return
		}
		l.lineBuf[l.lineLen] = c
		l.lineLen++
		return
	}
	f.atLineStart = false
	if isWordStart(c) {
		// potential marker line: buffer until the newline resolves it
		l.heredocCandidate = true
		if l.lineLen >= len(l.lineBuf) {
			l.fail(l.curPos(), "heredoc line longer than internal line buffer")
			return
		}
		l.lineBuf[l.lineLen] = c
		l.lineLen++
		return
	}
	// a line starting with '$' or '%' is template content, not a marker
	l.emitHeredocLineIndent(f)
	switch c {
	case '$':
		l.state = stStringDollar
	case '%':
		l.state = stPctPending
	default:
		if !l.writeBody(f, c, l.prevPos()) {
			return
		}
	}
}

// emitHeredocLineIndent flushes buffered leading indentation of a content
// line. For the <<- form all leading indentation is dropped; the closing
// marker line is recognized separately and is never emitted, so this streaming
// rule needs no look-ahead to the marker's own indentation.
func (l *Lexer) emitHeredocLineIndent(f *frame) {
	if l.lineLen == 0 {
		return
	}
	if !l.heredocIndent {
		for i := 0; i < l.lineLen; i++ {
			if !l.writeBody(f, l.lineBuf[i], f.segStart) {
				return
			}
		}
		l.lineLen = 0
		return
	}
	l.lineLen = 0
}

// handleHeredocNewline either recognizes the closing marker line or emits the
// buffered line as content followed by a normalized LF.
func (l *Lexer) handleHeredocNewline(f *frame) {
	line := l.lineBuf[:l.lineLen]
	if l.heredocCandidate && l.isHeredocMarkerLine(line, f) {
		closeBegin := Pos{
			Offset: l.off - l.lineLen - 1,
			Line:   l.line,
			Column: 1 + l.lineLeadingSpaces(line),
		}
		l.lineLen = 0
		l.heredocCandidate = false
		l.emit(Event{
			Kind:  EvHeredocClose,
			Begin: closeBegin,
			End:   l.prevPos(),
			Text:  f.marker[:f.markerLen],
		})
		resume := f.resume
		l.popFrame()
		l.restoreAfterFrame(resume)
		return
	}
	// content line: emit buffered indentation/bytes then the newline
	if l.heredocCandidate {
		// the candidate turned out to be ordinary text; flush its bytes,
		// honoring <<- indentation stripping
		l.flushBufferedContentLine(f)
		l.heredocCandidate = false
	}
	l.flushSegment(f, l.prevPos())
	l.beginSegment(f, l.prevPos())
	if !l.appendWork('\n') {
		return
	}
	l.flushSegment(f, l.curPos())
	f.atLineStart = true
	f.lineIndent = 0
	l.lineLen = 0
}

// flushBufferedContentLine emits a fully buffered (candidate) line that turned
// out not to be the closing marker. The line buffer holds indentation followed
// by content bytes.
func (l *Lexer) flushBufferedContentLine(f *frame) {
	start := 0
	if l.heredocIndent {
		start = l.lineLeadingSpaces(l.lineBuf[:l.lineLen])
	}
	for i := start; i < l.lineLen; i++ {
		if !l.writeBody(f, l.lineBuf[i], l.prevPos()) {
			return
		}
	}
	l.lineLen = 0
}

func (l *Lexer) lineLeadingSpaces(line []byte) int {
	n := 0
	for n < len(line) && isSpace(line[n]) {
		n++
	}
	return n
}

// isHeredocMarkerLine reports whether the buffered line is a valid closing
// marker line. Standard heredocs require the marker at column 1 with no
// surrounding bytes; <<- allows arbitrary leading indentation.
func (l *Lexer) isHeredocMarkerLine(line []byte, f *frame) bool {
	idx := 0
	if l.heredocIndent {
		idx = l.lineLeadingSpaces(line)
	}
	rest := line[idx:]
	if len(rest) != f.markerLen {
		return false
	}
	for i := 0; i < f.markerLen; i++ {
		if rest[i] != f.marker[i] {
			return false
		}
	}
	return true
}
