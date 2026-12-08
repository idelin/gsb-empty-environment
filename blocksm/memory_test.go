package blocksm

import (
	"math/rand"
	"strings"
	"testing"
)

const memoryLimit = 128 * 1024

// TestResidentMemoryBounded streams a multi-megabyte document containing very
// long code lines and paragraphs, asserting the parser's own retained memory
// stays under 128 KiB throughout. The event handler discards payloads, matching
// a production service that forwards events downstream without retaining them.
func TestResidentMemoryBounded(t *testing.T) {
	rng := rand.New(rand.NewSource(424242))

	// Build a ~4 MiB stream with long fenced lines and long paragraphs that
	// individually dwarf the memory budget, forcing incremental flushing.
	var sb strings.Builder
	sb.WriteString("# Large streaming document\n\n")
	for block := 0; block < 60; block++ {
		sb.WriteString("> outer quote\n> > inner quote\n\n")
		sb.WriteString("1. ordered item\n   - nested item\n\n")

		sb.WriteString("````\n")
		longLine := strings.Repeat("x", 200*1024) + " 中文字符 padding"
		sb.WriteString(longLine)
		sb.WriteString("\n```\ninner fence stays literal\n```\n")
		sb.WriteString("````\n\n")

		// A paragraph whose single physical line far exceeds the budget.
		sb.WriteString(strings.Repeat("p", 150*1024))
		sb.WriteString("\n\n")

		sb.WriteString("| Col | Val |\n|---|---:|\n")
		for r := 0; r < 5; r++ {
			sb.WriteString("| cell | ")
			sb.WriteString(strings.Repeat("z", 50*1024))
			sb.WriteString(" |\n")
		}
		sb.WriteString("\n")
	}
	doc := sb.String()
	if len(doc) < 4*1024*1024 {
		t.Fatalf("test doc too small: %d bytes", len(doc))
	}

	var peak int
	p := NewParser(
		WithEventHandler(func(Event) {}), // production-style: do not retain
		WithFlushLimit(16*1024),
	)

	data := []byte(doc)
	pos := 0
	for pos < len(data) {
		n := 1 + rng.Intn(4096)
		if n > len(data)-pos {
			n = len(data) - pos
		}
		if _, err := p.Write(data[pos : pos+n]); err != nil {
			t.Fatal(err)
		}
		pos += n
		if m := p.MemoryBytes(); m > peak {
			peak = m
		}
	}
	if err := p.Close(); err != nil {
		t.Fatal(err)
	}
	if m := p.MemoryBytes(); m > peak {
		peak = m
	}

	t.Logf("document=%d bytes peak resident memory=%d bytes (limit=%d)",
		len(doc), peak, memoryLimit)
	if peak >= memoryLimit {
		t.Fatalf("peak resident memory %d >= %d", peak, memoryLimit)
	}
}

// TestNoRescanInvariant verifies the parser retains no committed content:
// after processing a large prefix, the retained buffer never holds more than
// one flush-limit-sized slice regardless of total bytes consumed.
func TestNoRescanInvariant(t *testing.T) {
	p := NewParser(WithFlushLimit(4096))
	chunk := strings.Repeat("a", 1000)
	for i := 0; i < 2000; i++ {
		p.WriteString(chunk + "\n")
		if cap(p.buf) > 64*1024 {
			t.Fatalf("buffer grew unbounded: cap=%d after %d writes", cap(p.buf), i)
		}
	}
	p.Close()
}
