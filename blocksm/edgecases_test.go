package blocksm

import (
	"reflect"
	"strings"
	"testing"
)

func collectParse(doc string) ([]Event, *Node, *Parser) {
	var events []Event
	p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))
	p.WriteString(doc)
	p.Close()
	return events, BuildTree(events, nil), p
}

func findNodes(n *Node, kind Kind, out []*Node) []*Node {
	if n.Kind == kind {
		out = append(out, n)
	}
	for _, c := range n.Children {
		out = findNodes(c, kind, out)
	}
	return out
}

// A four-backtick fence must treat inner triple backticks as literal content.
func TestFourBacktickWrapsTriple(t *testing.T) {
	doc := "````\n```\nhello\n```\n````\n"
	_, tree, _ := collectParse(doc)
	codes := findNodes(tree, KindFencedCode, nil)
	if len(codes) != 1 {
		t.Fatalf("want exactly 1 code block, got %d", len(codes))
	}
	c := codes[0]
	if c.Fence != '`' || c.FenceLen != 4 {
		t.Fatalf("want 4-backtick fence, got %q len=%d", c.Fence, c.FenceLen)
	}
	want := "```\nhello\n```"
	if c.Text != want {
		t.Fatalf("code text mismatch:\n got=%q\nwant=%q", c.Text, want)
	}
}

// Tilde fences and mixed fence lengths must not cross-close.
func TestTildeAndMixedFences(t *testing.T) {
	// A triple-backtick line inside a tilde fence is literal; only the tilde
	// run of matching length closes it. The final short tilde run is content.
	doc := "~~~~\n```\nstill inside tilde\n~~~~\n"
	_, tree, _ := collectParse(doc)
	codes := findNodes(tree, KindFencedCode, nil)
	if len(codes) != 1 {
		t.Fatalf("want 1 tilde code block, got %d", len(codes))
	}
	want := "```\nstill inside tilde"
	if codes[0].Text != want {
		t.Fatalf("tilde block closed early: %q", codes[0].Text)
	}
}

func TestClosingFenceIndentationAndTrailingSpace(t *testing.T) {
	cases := map[string]bool{
		// up to three leading spaces close; four do not
		"```\nbody\n```\n":     true,
		"```\nbody\n ```\n":    true,
		"```\nbody\n  ```\n":   true,
		"```\nbody\n   ```\n":  true,
		"```\nbody\n    ```\n": false,
		// trailing spaces/tabs allowed, other text is not
		"```\nbody\n```   \n": true,
		"```\nbody\n```\t\n":  true,
		"```\nbody\n``` x\n":  false,
		// shorter fence cannot close a longer opener
		"`````\nbody\n````\n`````\n": false,
	}
	for doc, shouldClose := range cases {
		_, tree, _ := collectParse(doc)
		codes := findNodes(tree, KindFencedCode, nil)
		if len(codes) != 1 {
			t.Fatalf("doc %q: want 1 code block, got %d", doc, len(codes))
		}
		// Closed blocks contain only "body"; an unclosed fence still carries
		// the would-be closing line as literal code content.
		gotClosed := codes[0].Text == "body"
		if gotClosed != shouldClose {
			t.Errorf("doc %q: closed=%v want=%v text=%q", doc, gotClosed, shouldClose, codes[0].Text)
		}
	}
}

// An opening backtick fence rejects a backtick inside its info string: the
// line must stay ordinary paragraph text rather than start a code block.
func TestBacktickInfoStringRejected(t *testing.T) {
	doc := "``` a`b\nbody\n```\n"
	_, tree, _ := collectParse(doc)
	codes := findNodes(tree, KindFencedCode, nil)
	paras := findNodes(tree, KindParagraph, nil)
	// The first line opens no fence at that point; it becomes paragraph text.
	if len(paras) == 0 || !strings.HasPrefix(paras[0].Text, "``` a`b") {
		t.Fatalf("backtick-info line should be paragraph text, got paras=%+v codes=%d", paras, len(codes))
	}
}

// A tilde fence may freely contain backticks in its info string.
func TestTildeInfoAllowsBacktick(t *testing.T) {
	doc := "~~~ a`b\nbody\n~~~\n"
	events, _, _ := collectParse(doc)
	for _, ev := range events {
		if oe, ok := ev.(OpenEvent); ok && oe.Node.Kind == KindFencedCode {
			if oe.Node.Lang != "a`b" {
				t.Fatalf("tilde info string mismatch: %q", oe.Node.Lang)
			}
			return
		}
	}
	t.Fatal("expected a tilde code block to open")
}

// Multi-byte runes split across writes must reassemble into identical text.
func TestSplitUTF8AcrossWrites(t *testing.T) {
	doc := "snow: ❄️ ☃ 中文\nline two 日本語\n"
	whole, wholeTree, _ := collectParse(doc)

	var byteEvents []Event
	p := NewParser(WithEventHandler(func(ev Event) { byteEvents = append(byteEvents, ev) }))
	for _, c := range []byte(doc) {
		p.Write([]byte{c})
	}
	p.Close()
	byteTree := BuildTree(byteEvents, nil)

	if !equalEventCanonical(whole, byteEvents) {
		t.Fatalf("UTF-8 split produced different events")
	}
	if !treesEqual(wholeTree, byteTree) {
		t.Fatalf("UTF-8 split produced different trees")
	}
	paras := findNodes(byteTree, KindParagraph, nil)
	if len(paras) != 1 || !strings.Contains(paras[0].Text, "中文") ||
		!strings.Contains(paras[0].Text, "日本語") {
		t.Fatalf("runes corrupted: %+v", paras)
	}
}

func equalEventCanonical(a, b []Event) bool {
	return reflect.DeepEqual(canonicalize(a), canonicalize(b))
}

func treesEqual(a, b *Node) bool {
	return reflect.DeepEqual(canonicalTree(a), canonicalTree(b))
}
