package blocksm

import (
	"strings"
	"testing"
)

// TestOpenTailCodeAndTable verifies the speculative tail for an unclosed code
// fence and a partially streamed table, including deterministic snapshots.
func TestOpenTailCodeAndTable(t *testing.T) {
	t.Run("unclosed fence", func(t *testing.T) {
		doc := "````\ninner ``` line\nstill streaming"
		var events []Event
		p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))
		p.WriteString(doc)
		tail := p.OpenTail()
		mid := BuildTree(events, tail)
		codes := findNodes(mid, KindFencedCode, nil)
		if len(codes) != 1 || !codes[0].Open {
			t.Fatalf("expected one open code block, got %+v", codes)
		}
		if !strings.Contains(codes[0].Text, "inner ``` line") {
			t.Fatalf("fence content lost: %q", codes[0].Text)
		}
		p.Close()
		final := BuildTree(events, nil)
		if shapeOf(final) != shapeOf(mid) {
			t.Fatalf("code fence snapshot/final differ")
		}
	})

	t.Run("partial table", func(t *testing.T) {
		// The body row is terminated, but the table has no blank line or other
		// block to finalize it, so it stays a speculative open leaf.
		doc := "| A | B |\n|---|---:|\n| 1 | 2 |\n"
		var events []Event
		p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))
		p.WriteString(doc)
		tail := p.OpenTail()
		mid := BuildTree(events, tail)
		tables := findNodes(mid, KindTable, nil)
		if len(tables) != 1 {
			t.Fatalf("expected one table, got %d", len(tables))
		}
		rows := findNodes(tables[0], KindTableRow, nil)
		if len(rows) != 2 || !rows[0].Header {
			t.Fatalf("table rows wrong: %+v", rows)
		}
		p.Close()
		final := BuildTree(events, nil)
		if shapeOf(final) != shapeOf(mid) {
			t.Fatalf("table snapshot/final differ")
		}
	})
}
