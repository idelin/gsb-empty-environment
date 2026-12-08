package streamlex

// recordLabel stores a bare label word into the label buffer and emits the
// label event. The event text aliases the fixed label buffer and stays valid
// only until the next label (or block open) overwrites it.
func (l *Lexer) recordLabel(word []byte, begin, end Pos, quoted bool) {
	if l.labelCnt >= maxLabels {
		l.fail(begin, "too many block labels")
		return
	}
	if l.labelLen+len(word) > labelBufSize {
		l.fail(begin, "block labels longer than internal label buffer")
		return
	}
	start := l.labelLen
	l.labelLen += copy(l.labelBuf[start:], word)
	l.labels[l.labelCnt] = labelEntry{
		begin:  begin,
		start:  start,
		end:    l.labelLen,
		quoted: quoted,
	}
	le := l.labels[l.labelCnt]
	l.emit(Event{
		Kind:  EvBlockLabel,
		Begin: begin,
		End:   end,
		Text:  l.labelBuf[le.start:le.end],
	})
	l.labelCnt++
}

// startLabelString opens a quoted block label. The label string supports the
// same escape sequences as a normal string but writes decoded bytes directly
// into the label buffer; interpolations are rejected inside labels.
func (l *Lexer) startLabelString() {
	open := l.prevPos()
	l.labelEntryStart = l.labelLen
	f := l.pushFrame(fLabelString, open, stGapHdr)
	if f == nil {
		return
	}
	l.emit(Event{Kind: EvStringOpen, Begin: open, End: l.curPos()})
	l.state = stString
}

// finishLabelString is invoked when a quoted label's closing quote is seen.
func (l *Lexer) finishLabelString(closePos Pos) {
	f := l.popFrame()
	begin := f.openPos
	l.emit(Event{Kind: EvStringClose, Begin: closePos, End: l.curPos()})
	// decoded bytes were appended directly into labelBuf while scanning
	start := l.labelEntryStart
	end := l.labelLen
	if l.labelCnt >= maxLabels {
		l.fail(begin, "too many block labels")
		return
	}
	l.labels[l.labelCnt] = labelEntry{begin: begin, start: start, end: end, quoted: true}
	l.emit(Event{
		Kind:  EvBlockLabel,
		Begin: begin,
		End:   l.curPos(),
		Text:  l.labelBuf[start:end],
	})
	l.labelCnt++
	if l.err != nil {
		return
	}
	l.state = stGapHdr
}
