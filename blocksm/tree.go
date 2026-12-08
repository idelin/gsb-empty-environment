package blocksm

// OpenTail returns the speculative tail as synthetic open events for exactly
// the nodes whose OpenEvent has not yet been emitted on the committed stream.
// Open containers (quotes, lists, items) already emitted their OpenEvent when
// they were entered, so only the currently open leaf is returned; callers
// reconstruct the full picture with [BuildTree], which keeps already-open
// containers on its stack and attaches the tail leaf beneath them. The parser
// retains ownership of its internal state and keeps no committed history.
func (p *Parser) OpenTail() []Event {
	if p.leaf == nil {
		return nil
	}
	return p.openLeafEvents()
}

// openLeafEvents materializes the speculative leaf, expanding a table into its
// row/cell subtree so the snapshot matches the committed tree shape.
func (p *Parser) openLeafEvents() []Event {
	l := p.leaf
	parent := p.parentID()
	switch l.kind {
	case leafTable:
		var out []Event
		// The table reuses the paragraph node id, whose OpenEvent was already
		// emitted; only its row/cell subtree is still speculative.
		table := l.node

		header := &Node{ID: p.newID(), Kind: KindTableRow, Open: true, Header: true}
		out = append(out, OpenEvent{EventBase{table.ID}, header})
		out = append(out, p.cellEvents(header.ID, l.headerRows[0], l.align)...)
		out = append(out, CloseEvent{EventBase{table.ID}, header.ID})

		for _, row := range l.bodyRows {
			tr := &Node{ID: p.newID(), Kind: KindTableRow, Open: true}
			out = append(out, OpenEvent{EventBase{table.ID}, tr})
			out = append(out, p.cellEvents(tr.ID, row, l.align)...)
			out = append(out, CloseEvent{EventBase{table.ID}, tr.ID})
		}
		return out
	default:
		// Paragraph and code leaves already emitted their OpenEvent when they
		// were created. The speculative tail is only the buffered, not-yet
		// committed text; attach it to the existing open leaf node.
		if len(l.pending) == 0 {
			return nil
		}
		return []Event{LeafEvent{EventBase{parent}, l.node.ID, string(l.pending)}}
	}
}

func (p *Parser) cellEvents(rowID int64, cells []string, align []Alignment) []Event {
	var out []Event
	for i, text := range cells {
		cell := &Node{ID: p.newID(), Kind: KindTableCell, Open: true}
		if i < len(align) {
			cell.Align = []Alignment{align[i]}
		}
		out = append(out, OpenEvent{EventBase{rowID}, cell})
		out = append(out, LeafEvent{EventBase{cell.ID}, cell.ID, text})
		out = append(out, CloseEvent{EventBase{rowID}, cell.ID})
	}
	return out
}

func cloneNode(n *Node) *Node {
	cp := *n
	if n.Align != nil {
		cp.Align = append([]Alignment(nil), n.Align...)
	}
	cp.Children = nil
	cp.Parent = nil
	return &cp
}

// BuildTree replays a committed event stream together with a speculative tail
// (typically [Parser.OpenTail]) into a standalone block tree rooted at a
// synthetic document node. Pass a nil tail once the document has been Closed.
// Leaf text is assembled onto [Node.Text].
func BuildTree(events []Event, tail []Event) *Node {
	root := &Node{ID: 0, Kind: KindDocument}
	stack := []*Node{root}
	index := map[int64]*Node{0: root}

	find := func(id int64) *Node { return index[id] }

	all := make([]Event, 0, len(events)+len(tail))
	all = append(all, events...)
	all = append(all, tail...)

	for _, ev := range all {
		switch e := ev.(type) {
		case OpenEvent:
			parent := find(e.Parent)
			if parent == nil {
				parent = root
			}
			n := cloneNode(e.Node)
			n.Parent = parent
			parent.Children = append(parent.Children, n)
			stack = append(stack, n)
			index[n.ID] = n
		case CloseEvent:
			if n := find(e.ID); n != nil && n != root {
				n.Open = false
				// Remove exactly the target node; descendant nodes above it
				// must already have been closed by a well-formed stream, so
				// they are simply dropped from the open-stack view.
				for i := len(stack) - 1; i >= 1; i-- {
					if stack[i].ID == e.ID {
						stack = append(stack[:i], stack[i+1:]...)
						break
					}
				}
			}
		case LeafEvent:
			if n := find(e.ID); n != nil {
				if n.Text != "" {
					n.Text += "\n"
				}
				n.Text += e.Data
			}
		}
	}
	return root
}
