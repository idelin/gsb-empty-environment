package blocksm

import (
	"fmt"
	"testing"
)

// topLevelBlocks returns the structural blocks directly under the document.
// List and list-item containers are kept as a single list entry.
func topLevelBlocks(root *Node) []*Node {
	var out []*Node
	for _, n := range root.Children {
		out = append(out, n)
	}
	return out
}

// TestStructure verifies the committed block tree of a representative document.
func TestStructure(t *testing.T) {
	doc := "# Title\n\n" +
		"> quote line\n> > nested quote\n\n" +
		"1. first\n2. second\n   - nested bullet\n\n" +
		"````\n```\ncode here\n```\n````\n\n" +
		"| A | B |\n|---|---:|\n| 1 | 2 |\n"
	var events []Event
	p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))
	p.WriteString(doc)
	p.Close()
	root := BuildTree(events, nil)

	if root.Kind != KindDocument {
		t.Fatalf("root kind = %v", root.Kind)
	}
	// The tree nests ListItem nodes inside List; the top-level blocks are found
	// by walking past list/list-item containers to their structural block level.
	top := topLevelBlocks(root)
	wantTop := []Kind{
		KindHeading, KindBlockQuote, KindList, KindFencedCode, KindTable,
	}
	if len(top) != len(wantTop) {
		t.Fatalf("top-level children = %d, want %d", len(top), len(wantTop))
	}
	for i, k := range wantTop {
		if top[i].Kind != k {
			t.Fatalf("child %d kind = %v, want %v", i, top[i].Kind, k)
		}
	}

	// Nested quote: block_quote > paragraph, with the inner > > marker merged.
	quote := top[1]
	if len(quote.Children) != 1 || quote.Children[0].Kind != KindParagraph {
		t.Fatalf("quote structure wrong: %+v", quote.Children)
	}
	if quote.Children[0].Text != "quote line\nnested quote" {
		t.Fatalf("quote text = %q", quote.Children[0].Text)
	}

	// Ordered list with two items and a nested unordered list in item two.
	list := top[2]
	if !list.Ordered || list.Start != 1 || !list.Tight {
		t.Fatalf("ordered list flags wrong: %+v", list)
	}
	if len(list.Children) != 2 {
		t.Fatalf("ordered list items = %d", len(list.Children))
	}
	second := list.Children[1]
	nested := findNodes(second, KindList, nil)
	if len(nested) != 1 || nested[0].Ordered {
		t.Fatalf("nested bullet list wrong: %+v", nested)
	}

	// Four-backtick fence wrapping triple backticks.
	code := top[3]
	if code.FenceLen != 4 || code.Text != "```\ncode here\n```" {
		t.Fatalf("code block wrong: len=%d text=%q", code.FenceLen, code.Text)
	}

	// Table with header row, body row and right-aligned second column.
	table := top[4]
	if len(table.Align) != 2 || table.Align[1] != AlignRight {
		t.Fatalf("table alignment wrong: %+v", table.Align)
	}
	rows := findNodes(table, KindTableRow, nil)
	if len(rows) != 2 || !rows[0].Header || rows[1].Header {
		t.Fatalf("table rows wrong: %+v", rows)
	}
}

// TestOpenTailSpeculative checks the uncommitted tail exposed mid-document and
// confirms it joins the committed stream into the same final tree after Close.
func TestOpenTailSpeculative(t *testing.T) {
	doc := "> quote\n\n1. item one\n2. item two with a line that is not yet blank"
	var events []Event
	p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))

	// No trailing newline: the final line stays an open speculative leaf.
	p.WriteString(doc)
	tail := p.OpenTail()
	if len(tail) == 0 {
		t.Fatal("expected an open speculative tail")
	}
	midTree := BuildTree(events, tail)
	var openCount int
	var walk func(n *Node)
	walk = func(n *Node) {
		if n.Open {
			openCount++
		}
		for _, c := range n.Children {
			walk(c)
		}
	}
	walk(midTree)
	if openCount == 0 {
		t.Fatal("snapshot before Close should contain open nodes")
	}

	// After Close the committed-only tree must match the snapshot's shape once
	// the open flags are resolved.
	p.Close()
	finalTree := BuildTree(events, nil)
	if shapeOf(finalTree) != shapeOf(midTree) {
		t.Fatalf("snapshot and final tree differ\nsnapshot=%s\nfinal   =%s",
			shapeOf(midTree), shapeOf(finalTree))
	}
}

// shapeOf renders a node as its kind/text structure, ignoring ids and the
// transient Open flag, so a mid-stream snapshot and the final committed tree
// can be compared for identical block structure.
func shapeOf(n *Node) string {
	s := fmt.Sprintf("<%s", n.Kind)
	if n.Text != "" {
		s += " " + n.Text
	}
	s += ">"
	for _, c := range n.Children {
		s += shapeOf(c)
	}
	return s + "</>"
}
