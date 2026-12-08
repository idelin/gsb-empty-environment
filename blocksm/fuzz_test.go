package blocksm

import (
	"math/rand"
	"reflect"
	"testing"
)

// TestFuzzChunkBoundaries feeds a rich document through many randomized chunk
// schedules and asserts byte-identical event streams and trees against the
// single-write baseline. This directly covers the "any 1-byte / random-length /
// whole-document split" requirement.
func TestFuzzChunkBoundaries(t *testing.T) {
	baselineEvents, baselineTree := runChunks(t, sampleDoc, []int{len(sampleDoc) + 1})
	wantEvents := canonicalize(baselineEvents)
	wantTree := canonicalTree(baselineTree)

	for _, seed := range []int64{1, 2, 3, 7, 42, 99, 2026, 31337} {
		rng := rand.New(rand.NewSource(seed))
		for iter := 0; iter < 25; iter++ {
			data := []byte(sampleDoc)
			var events []Event
			p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))
			pos := 0
			for pos < len(data) {
				// Bias toward tiny chunks so multi-byte runes and CRLF pairs
				// are frequently split across writes.
				n := 1 + rng.Intn(5)
				if rng.Intn(4) == 0 {
					n = 1 + rng.Intn(64)
				}
				if n > len(data)-pos {
					n = len(data) - pos
				}
				if _, err := p.Write(data[pos : pos+n]); err != nil {
					t.Fatal(err)
				}
				pos += n
			}
			if err := p.Close(); err != nil {
				t.Fatal(err)
			}
			if !reflect.DeepEqual(wantEvents, canonicalize(events)) {
				t.Fatalf("seed=%d iter=%d event mismatch", seed, iter)
			}
			tree := BuildTree(events, nil)
			if !reflect.DeepEqual(wantTree, canonicalTree(tree)) {
				t.Fatalf("seed=%d iter=%d tree mismatch", seed, iter)
			}
		}
	}
}

// TestDeepNestingMemory builds a deeply nested list/quote stack and confirms
// the active stack stays well within the resident budget.
func TestDeepNestingMemory(t *testing.T) {
	var sb []byte
	for i := 0; i < 400; i++ {
		for j := 0; j < i; j++ {
			sb = append(sb, '>')
			sb = append(sb, ' ')
		}
		sb = append(sb, []byte("level text\n")...)
	}
	doc := string(sb)

	var peak int
	p := NewParser(WithEventHandler(func(Event) {}))
	for i := 0; i < len(doc); i++ {
		p.Write([]byte{doc[i]})
		if m := p.MemoryBytes(); m > peak {
			peak = m
		}
	}
	p.Close()
	t.Logf("deep nesting peak=%d bytes (limit=%d)", peak, memoryLimit)
	if peak >= memoryLimit {
		t.Fatalf("deep nesting peak %d >= %d", peak, memoryLimit)
	}
}

// TestResetReusesMachine verifies Reset returns to a clean state so the same
// parser instance can stream independent documents back to back.
func TestResetReusesMachine(t *testing.T) {
	var events []Event
	p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))
	p.WriteString("# first\n")
	p.Close()
	p.Reset()

	events = nil
	p.WriteString("# second\n")
	p.Close()

	var ref []Event
	p2 := NewParser(WithEventHandler(func(ev Event) { ref = append(ref, ev) }))
	p2.WriteString("# second\n")
	p2.Close()
	if !reflect.DeepEqual(canonicalize(events), canonicalize(ref)) {
		t.Fatal("Reset did not return parser to a clean state")
	}
}
