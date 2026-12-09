package kdl

import (
	"math/rand"
	"reflect"
	"testing"
)

const equivalenceCorpus = `// leading line comment
(node-type)root-node value-type "first" bare-value 12 -3 0x1F 0o77 0b101 1_000 1.25e-3
keywords #true #false #null #nan #inf #-inf
strings "tab\there newline\nend" "unicode \u{1F600} \u0041" #"contains \"? no escapes: \n"# ##"hash "quote" #x"##
multi """
  alpha
  beta

  gamma
  """
props repeated=1 repeated="two" final=3
children parent {
  child-one arg key=value;
  child-two {
    deep "x"
  }
}
/-commented-node skipped "x" k=1 {
  hidden-child
}
visible /-dropped-arg "kept" /-dropped-prop=9 kept=2 /-{
  muted-child
}
continue node one two \  // continuation comment
  three four
block-node /* outer /* inner */ still outer */ after-comment
nested-comment /* a /* b /* c */ c */ b */ done
unicode café_Ω:ns "日本語"
`

func fixedChunks(src string, size int) [][]byte {
	var chunks [][]byte
	for start := 0; start < len(src); start += size {
		end := start + size
		if end > len(src) {
			end = len(src)
		}
		chunks = append(chunks, []byte(src[start:end]))
	}
	return chunks
}

func randomChunks(src string, seed int64) [][]byte {
	rng := rand.New(rand.NewSource(seed))
	var chunks [][]byte
	for start := 0; start < len(src); {
		size := 1 + rng.Intn(37)
		end := start + size
		if end > len(src) {
			end = len(src)
		}
		chunks = append(chunks, []byte(src[start:end]))
		start = end
	}
	return chunks
}

func collectChunks(t *testing.T, src string, chunks [][]byte) []Event {
	t.Helper()
	collector := &EventCollector{}
	if err := ParseChunks(chunks, collector.Handle); err != nil {
		t.Fatalf("chunked parse failed: %v", err)
	}
	return collector.Events
}

func TestChunkEquivalence(t *testing.T) {
	whole, err := Collect([]byte(equivalenceCorpus))
	if err != nil {
		t.Fatalf("one-shot parse failed: %v", err)
	}
	if len(whole) == 0 {
		t.Fatal("expected events")
	}

	for size := 1; size <= 64; size++ {
		got := collectChunks(t, equivalenceCorpus, fixedChunks(equivalenceCorpus, size))
		if !reflect.DeepEqual(whole, got) {
			t.Fatalf("fixed chunk size %d produced different events\nwhole=%#v\ngot=%#v", size, whole, got)
		}
	}

	for seed := int64(1); seed <= 200; seed++ {
		got := collectChunks(t, equivalenceCorpus, randomChunks(equivalenceCorpus, seed))
		if !reflect.DeepEqual(whole, got) {
			t.Fatalf("random chunk seed %d produced different events", seed)
		}
	}
}

func TestByteByByteEquivalence(t *testing.T) {
	whole, err := Collect([]byte(equivalenceCorpus))
	if err != nil {
		t.Fatal(err)
	}
	collector := &EventCollector{}
	parser := NewParser(collector.Handle)
	for i := 0; i < len(equivalenceCorpus); i++ {
		if err := parser.Feed([]byte{equivalenceCorpus[i]}); err != nil {
			t.Fatalf("byte %d failed: %v", i, err)
		}
	}
	if err := parser.Close(); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(whole, collector.Events) {
		t.Fatal("byte-by-byte events differ")
	}
}

func TestDocumentDedupAndNesting(t *testing.T) {
	doc, err := ParseDocument([]byte(`root a=1 a=2 b="x" {
  child 1 2
}`))
	if err != nil {
		t.Fatal(err)
	}
	if len(doc.Nodes) != 1 {
		t.Fatalf("root nodes = %d", len(doc.Nodes))
	}
	root := doc.Nodes[0]
	if root.Name != "root" {
		t.Fatalf("name = %q", root.Name)
	}
	if got := root.Properties["a"].Text; got != "2" {
		t.Fatalf("last-wins a = %q", got)
	}
	if got := root.Properties["b"].Text; got != "x" {
		t.Fatalf("b = %q", got)
	}
	if want := []string{"a", "b"}; !reflect.DeepEqual(root.PropertyOrder, want) {
		t.Fatalf("order = %v", root.PropertyOrder)
	}
	if len(root.Children) != 1 || len(root.Children[0].Args) != 2 {
		t.Fatalf("children/args = %#v", root.Children)
	}
}
