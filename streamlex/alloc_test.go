package streamlex

import (
	"bytes"
	"testing"
)

func noopSink(Event) {}

func TestLexerHotPathAllocs(t *testing.T) {
	data := bytes.Repeat([]byte(goldenSrc), 4)
	l := New(noopSink)
	if _, err := l.Write(data[:3]); err != nil {
		t.Fatal(err)
	}
	n := testing.AllocsPerRun(3, func() {
		l.Reset()
		if _, err := l.Write(data); err != nil {
			t.Fatal(err)
		}
		if err := l.End(); err != nil {
			t.Fatal(err)
		}
	})
	t.Logf("hot-path allocs/run = %.2f", n)
	if n > 0 {
		t.Fatalf("hot path allocated %.2f times", n)
	}
}
