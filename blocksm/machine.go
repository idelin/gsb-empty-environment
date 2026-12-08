package blocksm

// emit dispatches an event after stamping it with the current parent id, so
// callers never have to thread parentage manually.
func (p *Parser) emit(ev Event) {
	switch e := ev.(type) {
	case OpenEvent:
		if e.Parent == 0 {
			e.Parent = p.parentID()
		}
		ev = e
	case CloseEvent:
		if e.Parent == 0 {
			e.Parent = p.parentID()
		}
		ev = e
	case LeafEvent:
		if e.Parent == 0 {
			e.Parent = p.parentID()
		}
		ev = e
	}
	p.handler(ev)
}

// processLine advances the machine by one physical line. It is the only place
// container/leaf transitions happen; committed prefixes are never revisited.
func (p *Parser) processLine(raw []byte) {
	pr := parsePrefix(raw)

	// A fenced code block swallows every line verbatim until its closing fence.
	// Blank lines are ordinary code content, not structural.
	if p.leafOpen() && p.leaf.kind == leafCode {
		if !pr.blank && p.isClosingFence(pr) {
			p.sealLeaf()
			return
		}
		p.emitCodeLine(pr.content)
		return
	}

	if pr.blank {
		p.handleBlank()
		return
	}

	p.reconcile(pr)
	p.handleContent(pr)
}

// handleBlank processes a line that is blank after marker stripping.
func (p *Parser) handleBlank() {
	if p.leafOpen() && p.leaf.kind != leafCode {
		p.sealLeaf()
	}
	// A blank line loosens the innermost list (if any). Every live frame is
	// recorded as dormant so that a following content line without a matching
	// marker closes the surplus containers; the tight/loose flag is only
	// applied to the list that actually owns the blank line.
	loosened := false
	for i := len(p.frames) - 1; i >= 0; i-- {
		f := p.frames[i]
		if f.list != nil && !loosened {
			f.list.Tight = false
			loosened = true
		}
		f.blankSeen = true
	}
}

// isClosingFence checks the content slice of a parsed prefix against the open
// code fence, honoring the <=3 indentation and trailing-whitespace rules.
func (p *Parser) isClosingFence(pr prefix) bool {
	l := p.leaf
	cols, rest := leadingSpaces(pr.content)
	// CommonMark measures fence indentation in absolute columns: at most three
	// leading spaces, regardless of the enclosing list/quote depth.
	return fenceClose(rest, cols, l.fence, l.fenceLen)
}

// reconcile opens and closes quote/list frames so the live stack matches the
// marker chain of the current non-blank line. Lazy paragraph continuation
// lines (no new markers) leave the stack untouched.
func (p *Parser) reconcile(pr prefix) {
	if len(pr.markers) == 0 {
		// Lazy continuation line: any container left dormant by a preceding
		// blank line is finished, because this line carries no marker that
		// reopens it. An active item/quote stays open for continuation.
		for len(p.frames) > 0 && p.frames[len(p.frames)-1].blankSeen {
			p.popFrame()
		}
		return
	}

	for _, m := range pr.markers {
		if m.kind == mkQuote {
			for len(p.frames) > 0 {
				top := p.frames[len(p.frames)-1]
				if top.node.Kind == KindBlockQuote {
					if !top.blankSeen {
						top.blankSeen = false
						break
					}
					// A quote left dormant by a blank line starts a fresh one.
					p.popFrame()
					continue
				}
				p.popFrame()
			}
			if len(p.frames) == 0 ||
				p.frames[len(p.frames)-1].node.Kind != KindBlockQuote ||
				p.frames[len(p.frames)-1].blankSeen {
				p.openQuote(m)
			}
			continue
		}

		for len(p.frames) > 0 {
			top := p.frames[len(p.frames)-1]
			// A quote (or other non-item frame) left dormant by a blank line
			// is finished before a list marker at the outer level opens.
			if top.node.Kind != KindListItem && top.blankSeen {
				p.popFrame()
				continue
			}
			if top.node.Kind != KindListItem {
				p.popFrame()
				continue
			}
			// Find whether an item at this marker column is still on the stack.
			sameCol := -1
			for i := len(p.frames) - 1; i >= 0; i-- {
				f := p.frames[i]
				if f.node.Kind == KindListItem && f.markerCol == m.col {
					sameCol = i
					break
				}
			}
			if sameCol >= 0 {
				target := p.frames[sameCol]
				// Unwind anything nested below the sibling item.
				for len(p.frames)-1 > sameCol {
					p.popFrame()
				}
				if p.listMatches(target, m) {
					p.advanceListItem(target, m)
				} else {
					// Same column, different list type: close the old list and
					// start a sibling list in the enclosing container.
					for len(p.frames) > 0 && len(p.frames)-1 >= sameCol {
						p.popFrame()
					}
					p.openListItem(m)
				}
				break
			}
			if top.markerCol < m.col {
				// Deeper marker: a nested list inside the current item.
				p.openListItem(m)
				break
			}
			p.popFrame() // marker is shallower: keep unwinding
		}
		if len(p.frames) == 0 {
			p.openListItem(m)
		}
	}

	// A shorter marker chain than the live stack closes the surplus depth.
	lastCol := -1
	if n := len(pr.markers); n > 0 {
		lastCol = pr.markers[n-1].col
	}
	for len(p.frames) > 0 && p.frames[len(p.frames)-1].markerCol > lastCol {
		p.popFrame()
	}
	// Finally drop any quote left dormant by a preceding blank line.
	for len(p.frames) > 0 && p.frames[len(p.frames)-1].node.Kind == KindBlockQuote &&
		p.frames[len(p.frames)-1].blankSeen {
		p.popFrame()
	}
}

func (p *Parser) openQuote(m marker) {
	node := &Node{ID: p.newID(), Kind: KindBlockQuote, Open: true, Level: m.col}
	p.emit(OpenEvent{Node: node})
	p.frames = append(p.frames, &frame{
		node:      node,
		markerCol: m.col,
	})
}

func (p *Parser) listMatches(f *frame, m marker) bool {
	if f.list == nil || f.list.Ordered != m.ordered {
		return false
	}
	if !m.ordered {
		return f.list.Marker == string(m.bullet)
	}
	return f.list.Marker == string(m.delimiter)
}

func (p *Parser) openListItem(m marker) {
	// A new (possibly nested) list starts a fresh structural scope; any open
	// leaf from the enclosing item must be sealed so its content is not
	// accidentally extended by lines belonging to the new item.
	if p.leafOpen() {
		p.sealLeaf()
	}
	list := &Node{
		ID:      p.newID(),
		Kind:    KindList,
		Open:    true,
		Ordered: m.ordered,
		Tight:   true,
		Level:   m.col,
	}
	if m.ordered {
		list.Start = m.number
		list.Marker = string(m.delimiter)
	} else {
		list.Marker = string(m.bullet)
	}
	listParent := p.parentID()
	p.emit(OpenEvent{EventBase: EventBase{Parent: listParent}, Node: list})

	item := &Node{ID: p.newID(), Kind: KindListItem, Open: true}
	p.emit(OpenEvent{EventBase: EventBase{Parent: list.ID}, Node: item})
	p.frames = append(p.frames, &frame{
		node:      item,
		list:      list,
		markerCol: m.col,
	})
}

// advanceListItem closes the current item of a compatible list and opens the
// next item without closing the list itself.
func (p *Parser) advanceListItem(f *frame, m marker) {
	if p.leafOpen() {
		p.sealLeaf()
	}
	p.emit(CloseEvent{ID: f.node.ID})
	item := &Node{ID: p.newID(), Kind: KindListItem, Open: true}
	listID := int64(0)
	if f.list != nil {
		listID = f.list.ID
	}
	p.emit(OpenEvent{EventBase: EventBase{Parent: listID}, Node: item})
	f.node = item
	f.blankSeen = false
	f.markerCol = m.col
}

// popFrame closes the topmost frame, sealing any open leaf first. When the
// last item of a list closes, the owning list closes with it.
func (p *Parser) popFrame() {
	if len(p.frames) == 0 {
		return
	}
	if p.leafOpen() {
		p.sealLeaf()
	}
	top := p.frames[len(p.frames)-1]
	p.frames = p.frames[:len(p.frames)-1]
	p.emit(CloseEvent{ID: top.node.ID})
	if top.list != nil {
		p.emit(CloseEvent{ID: top.list.ID})
	}
}

// handleContent dispatches a non-blank line's content to block classification
// or to the current speculative leaf.
func (p *Parser) handleContent(pr prefix) {
	content := pr.content

	if level, text, ok := atxHeading(content); ok {
		p.startHeading(level, text)
		return
	}
	if f, n, info, _, ok := fenceOpen(content); ok {
		if p.leafOpen() {
			p.sealLeaf()
		}
		p.openCode(f, n, info)
		return
	}
	// Setext underlines only apply to a still-revisable one-line paragraph.
	// This must be checked before thematic breaks, because "---" is both a
	// valid level-2 setext underline and a valid thematic break.
	if p.leafOpen() && p.leaf.kind == leafParagraph && !p.leaf.locked {
		if level, ok := setextUnderline(content); ok {
			p.convertToSetext(level)
			return
		}
	}

	if thematicBreak(content) {
		if p.leafOpen() {
			p.sealLeaf()
		}
		node := &Node{ID: p.newID(), Kind: KindThematicBreak, Open: true}
		p.emit(OpenEvent{Node: node})
		p.emit(CloseEvent{ID: node.ID})
		return
	}

	// Table delimiter turns a single buffered header line into a table.
	if p.leafOpen() && p.leaf.kind == leafParagraph && !p.leaf.locked &&
		len(p.leaf.pending) > 0 && !containsByte(p.leaf.pending, '\n') {
		if align, ok := tableDelimiter(string(content)); ok {
			p.openTable(string(p.leaf.pending), align)
			return
		}
	}

	if p.leafOpen() && p.leaf.kind == leafTable {
		if len(content) >= p.flushLimit {
			// A single over-wide row cannot be retained within the memory
			// budget; finalize the table and stream the row as a paragraph.
			p.sealLeaf()
			p.openParagraph(content)
			p.lockParagraph()
			return
		}
		// Keep tables bounded: once the accumulated rows approach the memory
		// budget, finalize the table and let the remaining rows flow into a
		// paragraph rather than buffering an unbounded number of wide cells.
		if p.leaf.retained() >= p.flushLimit {
			p.sealLeaf()
			p.openParagraph(content)
			p.lockParagraph()
			return
		}
		p.leaf.bodyRows = append(p.leaf.bodyRows, parseTableRow(string(content)))
		return
	}

	if p.leafOpen() && p.leaf.kind == leafParagraph {
		p.appendParagraphLine(content)
		return
	}

	p.openParagraph(content)
}

func (p *Parser) startHeading(level int, text string) {
	if p.leafOpen() {
		p.sealLeaf()
	}
	node := &Node{ID: p.newID(), Kind: KindHeading, Open: true, Level: level}
	p.emit(OpenEvent{Node: node})
	p.emit(LeafEvent{ID: node.ID, Data: text})
	p.emit(CloseEvent{ID: node.ID})
}

func containsByte(b []byte, c byte) bool { return byteIndex(b, c) >= 0 }
