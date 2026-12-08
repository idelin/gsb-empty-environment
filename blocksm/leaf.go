package blocksm

// leafKind enumerates the speculative/open leaf block types.
type leafKind int

const (
	leafNone leafKind = iota
	leafParagraph
	leafCode
	leafTable
)

// leafState is the single tail block that has not been permanently finalized.
// Only one leaf exists at any time; everything before it is committed and gone.
type leafState struct {
	kind leafKind
	node *Node

	// Paragraph state. pending holds the retained physical lines; locked means
	// some content has already been streamed as immutable events, so structural
	// revisions (setext, table) are no longer legal.
	pending []byte
	locked  bool

	// Code fence state.
	fence    byte
	fenceLen int

	// Table state: header text lines plus alignment derived from the delimiter.
	headerRows [][]string
	bodyRows   [][]string
	align      []Alignment
	headerLine string
}

func (p *Parser) leafOpen() bool { return p.leaf != nil && p.leaf.kind != leafNone }

func (p *Parser) sealLeaf() {
	if p.leaf == nil {
		return
	}
	l := p.leaf
	switch l.kind {
	case leafParagraph:
		p.flushParagraphPending()
		p.emit(CloseEvent{ID: l.node.ID})
	case leafCode:
		p.emit(CloseEvent{ID: l.node.ID})
	case leafTable:
		p.finalizeTableLeaf()
	}
	p.leaf = nil
}

func (l *leafState) retained() int {
	n := cap(l.pending)
	for _, row := range l.headerRows {
		for _, cell := range row {
			n += len(cell)
		}
	}
	for _, row := range l.bodyRows {
		for _, cell := range row {
			n += len(cell)
		}
	}
	n += len(l.headerLine)
	if l.align != nil {
		n += cap(l.align) * 4
	}
	return n
}

// openParagraph starts a speculative paragraph leaf.
func (p *Parser) openParagraph(line []byte) {
	node := &Node{ID: p.newID(), Kind: KindParagraph, Open: true}
	p.emit(OpenEvent{Node: node})
	p.leaf = &leafState{kind: leafParagraph, node: node}
	p.appendParagraphLine(line)
}

// appendParagraphLine retains one physical line for a still-revisable paragraph.
func (p *Parser) appendParagraphLine(line []byte) {
	l := p.leaf
	// A single physical line can itself exceed the flush limit when it arrives
	// already terminated. Stream its immutable prefix at a rune boundary rather
	// than buffering the whole line, keeping retained memory bounded.
	if len(line) >= p.flushLimit {
		if len(l.pending) > 0 {
			p.flushParagraphPending()
		}
		cut := runeBoundaryCut(line, p.flushLimit)
		if !l.locked {
			l.locked = true
		}
		p.emit(LeafEvent{ID: l.node.ID, Data: string(line[:cut])})
		line = line[cut:]
		for len(line) > 0 {
			c := runeBoundaryCut(line, p.flushLimit)
			p.emit(LeafEvent{ID: l.node.ID, Data: string(line[:c])})
			line = line[c:]
		}
		return
	}
	if len(l.pending) > 0 {
		l.pending = append(l.pending, '\n')
	}
	l.pending = append(l.pending, line...)
	// Bound the speculative paragraph: once its retained prefix exceeds the
	// flush limit, stream it as immutable content and lock the block so later
	// lines can no longer trigger a structural revision (setext/table).
	if len(l.pending) >= p.flushLimit && !l.locked {
		p.lockParagraph()
	}
}

// flushParagraphPending streams any retained paragraph bytes as one immutable
// event (without an embedded newline beyond those in the source content).
func (p *Parser) flushParagraphPending() {
	l := p.leaf
	if l == nil || len(l.pending) == 0 {
		return
	}
	p.emit(LeafEvent{ID: l.node.ID, Data: string(l.pending)})
	// Drop the backing array: the flushed bytes are now committed event data
	// and must no longer count against the parser's resident memory.
	l.pending = nil
}

// lockParagraph streams the retained prefix and forbids later structural
// revision, used when an over-long line forces partial flushing.
func (p *Parser) lockParagraph() {
	l := p.leaf
	if l == nil || l.locked {
		return
	}
	p.flushParagraphPending()
	l.locked = true
}

// convertToSetext turns the buffered single paragraph into a heading and seals
// it immediately. It is only reachable while the paragraph is unlocked.
func (p *Parser) convertToSetext(level int) {
	l := p.leaf
	id := l.node.ID
	text := string(l.pending)
	l.pending = l.pending[:0]
	l.node.Kind = KindHeading
	l.node.Level = level
	p.emit(LeafEvent{ID: id, Data: text})
	p.emit(CloseEvent{ID: id})
	p.leaf = nil
}

// openCode starts a fenced code block from the already classified opening line.
func (p *Parser) openCode(fence byte, length int, info string) {
	node := &Node{
		ID:       p.newID(),
		Kind:     KindFencedCode,
		Open:     true,
		Lang:     info,
		Fence:    fence,
		FenceLen: length,
	}
	p.emit(OpenEvent{Node: node})
	p.leaf = &leafState{
		kind:     leafCode,
		node:     node,
		fence:    fence,
		fenceLen: length,
	}
}

// emitCodeLine streams one complete in-fence physical line.
func (p *Parser) emitCodeLine(line []byte) {
	p.emit(LeafEvent{ID: p.leaf.node.ID, Data: string(line)})
}

// openTable converts the freshly started single-line paragraph into a table.
func (p *Parser) openTable(header string, align []Alignment) {
	l := p.leaf
	l.kind = leafTable
	l.node.Kind = KindTable
	l.node.Align = align
	l.align = align
	l.headerLine = header
	l.headerRows = append(l.headerRows, parseTableRow(header))
	l.pending = l.pending[:0]
}

// finalizeTableLeaf emits the full table subtree and its closing event.
func (p *Parser) finalizeTableLeaf() {
	l := p.leaf
	tableID := l.node.ID

	headerID := p.newID()
	p.emit(OpenEvent{EventBase: EventBase{Parent: tableID}, Node: &Node{ID: headerID, Kind: KindTableRow, Open: true, Header: true}})
	p.emitRowCells(headerID, l.headerRows[0], l.align)
	p.emit(CloseEvent{EventBase: EventBase{Parent: tableID}, ID: headerID})

	for _, row := range l.bodyRows {
		rowID := p.newID()
		p.emit(OpenEvent{EventBase: EventBase{Parent: tableID}, Node: &Node{ID: rowID, Kind: KindTableRow, Open: true}})
		p.emitRowCells(rowID, row, l.align)
		p.emit(CloseEvent{EventBase: EventBase{Parent: tableID}, ID: rowID})
	}
	p.emit(CloseEvent{EventBase: EventBase{Parent: p.parentID()}, ID: tableID})
}

func (p *Parser) emitRowCells(rowID int64, cells []string, align []Alignment) {
	for i, text := range cells {
		cell := &Node{ID: p.newID(), Kind: KindTableCell, Open: true}
		if i < len(align) {
			cell.Align = []Alignment{align[i]}
		}
		p.emit(OpenEvent{EventBase: EventBase{Parent: rowID}, Node: cell})
		p.emit(LeafEvent{EventBase: EventBase{Parent: cell.ID}, ID: cell.ID, Data: text})
		p.emit(CloseEvent{EventBase: EventBase{Parent: rowID}, ID: cell.ID})
	}
}
