package blocksm

import (
	"math/rand"
	"reflect"
	"testing"
)

// canonicalize turns an event stream into a value-comparable form: event type,
// parent id, node id/kind and payloads. Pointer fields are intentionally
// excluded because each parser run allocates fresh nodes.
func canonicalize(events []Event) []any {
	out := make([]any, 0, len(events))
	for _, ev := range events {
		switch e := ev.(type) {
		case OpenEvent:
			out = append(out, []any{
				"open", e.Parent, e.Node.ID, int(e.Node.Kind),
				e.Node.Level, e.Node.Ordered, e.Node.Start, e.Node.Marker,
				e.Node.Tight, e.Node.Lang, e.Node.Fence, e.Node.FenceLen,
				e.Node.Header, aligns(e.Node.Align),
			})
		case CloseEvent:
			out = append(out, []any{"close", e.Parent, e.ID})
		case LeafEvent:
			out = append(out, []any{"leaf", e.Parent, e.ID, e.Data})
		}
	}
	return out
}

func aligns(a []Alignment) []int {
	out := make([]int, len(a))
	for i, x := range a {
		out[i] = int(x)
	}
	return out
}

func canonicalTree(n *Node) any {
	if n == nil {
		return nil
	}
	children := make([]any, 0, len(n.Children))
	for _, c := range n.Children {
		children = append(children, canonicalTree(c))
	}
	return []any{
		int(n.Kind), n.ID, n.Open, n.Level, n.Ordered, n.Start, n.Marker,
		n.Tight, n.Lang, n.Fence, n.FenceLen, n.Header, n.Text,
		aligns(n.Align), children,
	}
}

func runChunks(t *testing.T, doc string, sizes []int) ([]Event, *Node) {
	t.Helper()
	var events []Event
	p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))
	data := []byte(doc)
	pos := 0
	si := 0
	for pos < len(data) {
		n := sizes[si%len(sizes)]
		si++
		if n > len(data)-pos {
			n = len(data) - pos
		}
		if k, err := p.Write(data[pos : pos+n]); err != nil || k != n {
			t.Fatalf("write n=%d k=%d err=%v", n, k, err)
		}
		pos += n
	}
	if err := p.Close(); err != nil {
		t.Fatal(err)
	}
	return events, BuildTree(events, nil)
}

func oneByteSizes(n int) []int {
	s := make([]int, n)
	for i := range s {
		s[i] = 1
	}
	return s
}

func randomSizes(rng *rand.Rand, n int) []int {
	s := make([]int, n)
	for i := range s {
		s[i] = 1 + rng.Intn(7)
	}
	return s
}

// sampleDoc exercises every supported construct and the tricky edge cases.
const sampleDoc = "" +
	"# Heading One\n" +
	"## Heading Two ##\n" +
	"\n" +
	"Plain paragraph that stays open until\nthe next blank line arrives.\n" +
	"\n" +
	"Setext heading\n" +
	"==============\n" +
	"Another setext\n" +
	"---------------\n" +
	"\n" +
	"> Top quote\n" +
	"> > Nested quote with **bold** text\n" +
	"> >\n" +
	"> back to level one\n" +
	">\n" +
	"> - bullet inside quote\n" +
	"> 1. ordered inside quote\n" +
	"\n" +
	"1. first ordered\n" +
	"2. second ordered\n" +
	"   - nested unordered\n" +
	"   - another nested\n" +
	"     1. deeply nested ordered\n" +
	"3. back to outer\n" +
	"\n" +
	"- unordered dash\n" +
	"+ plus marker\n" +
	"* star marker\n" +
	"\n" +
	"````markdown\n" +
	"```go\n" +
	"func main() {\n" +
	"\tprintln(\"hi\")\n" +
	"}\n" +
	"```\n" +
	"   ````\n" +
	"after code with 3-space closing fence above\n" +
	"\n" +
	"~~~~\n" +
	"tilde fence containing ``` backticks\n" +
	"~~~~\n" +
	"\n" +
	"| Name | Score | Note |\n" +
	"|:-----|------:|:----:|\n" +
	"| Ada  | 42    | A\\|B |\n" +
	"| Bob  | 7     |  x   |\n" +
	"\n" +
	"---\n" +
	"***\n" +
	"___\n" +
	"\n" +
	"UTF-8 雪花 snowman: ❄️ ☃ 中文测试 end.\n"

func TestDeterminismAcrossChunkings(t *testing.T) {
	wholeEvents, wholeTree := runChunks(t, sampleDoc, []int{len(sampleDoc) + 1})
	oneEvents, oneTree := runChunks(t, sampleDoc, oneByteSizes(len(sampleDoc)))

	if !reflect.DeepEqual(canonicalize(wholeEvents), canonicalize(oneEvents)) {
		t.Fatalf("event stream mismatch: whole vs 1-byte")
	}
	if !reflect.DeepEqual(canonicalTree(wholeTree), canonicalTree(oneTree)) {
		t.Fatalf("tree mismatch: whole vs 1-byte")
	}

	rng := rand.New(rand.NewSource(20261209))
	for iter := 0; iter < 40; iter++ {
		sizes := randomSizes(rng, len(sampleDoc))
		ev, tr := runChunks(t, sampleDoc, sizes)
		if !reflect.DeepEqual(canonicalize(wholeEvents), canonicalize(ev)) {
			t.Fatalf("event stream mismatch on iter %d sizes=%v", iter, sizes[:8])
		}
		if !reflect.DeepEqual(canonicalTree(wholeTree), canonicalTree(tr)) {
			t.Fatalf("tree mismatch on iter %d", iter)
		}
	}
}

func TestCRAndCRLFAreChunkIndependent(t *testing.T) {
	base := "# A\r\npara\r\n\r\n> q\r\n- x\r\n"
	variants := []string{
		base,
		"# A\npara\n\n> q\n- x\n",
		"# A\rpara\r\r> q\r- x\r",
	}
	var ref []any
	for vi, doc := range variants {
		whole, _ := runChunks(t, doc, []int{len(doc) + 1})
		byteEvents, _ := runChunks(t, doc, oneByteSizes(len(doc)))
		if !reflect.DeepEqual(canonicalize(whole), canonicalize(byteEvents)) {
			t.Fatalf("variant %d not chunk-independent", vi)
		}
		if vi == 0 {
			ref = canonicalize(whole)
		} else if !reflect.DeepEqual(ref, canonicalize(whole)) {
			t.Fatalf("line-ending variant %d produced different events", vi)
		}
	}
}
