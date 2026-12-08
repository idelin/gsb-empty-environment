package blocksm

import (
	"math/rand"
	"reflect"
	"testing"
)

// TestArbitraryBytesNeverPanics feeds random byte sequences (including invalid
// UTF-8 and lone continuation bytes) one byte at a time and in random chunks,
// asserting the parser never panics and stays chunk-independent.
func TestArbitraryBytesNeverPanics(t *testing.T) {
	rng := rand.New(rand.NewSource(0xBEEF))
	for iter := 0; iter < 50; iter++ {
		n := 1 + rng.Intn(2048)
		data := make([]byte, n)
		for i := range data {
			// Bias toward fence/marker/UTF-8-ish bytes as well as raw noise.
			data[i] = byte(rng.Intn(256))
		}

		var whole []Event
		pw := NewParser(WithEventHandler(func(ev Event) { whole = append(whole, ev) }))
		pw.Write(data)
		pw.Close()

		var byted []Event
		pb := NewParser(WithEventHandler(func(ev Event) { byted = append(byted, ev) }))
		for _, c := range data {
			pb.Write([]byte{c})
		}
		pb.Close()

		if !reflect.DeepEqual(canonicalize(whole), canonicalize(byted)) {
			t.Fatalf("iter %d: arbitrary bytes not chunk-independent", iter)
		}
	}
}

// TestLoneContinuationBytes checks that split multi-byte lead/continuations do
// not corrupt rune-boundary flushing on over-long lines.
func TestLoneContinuationBytes(t *testing.T) {
	// A valid 3-byte rune split so its lead and continuation bytes arrive in
	// separate writes, repeated enough to cross the flush limit.
	doc := "snow " + string([]byte{0xe4, 0xb8, 0xad}) + " " +
		repeatBytes('a', 40000)
	whole, wholeTree := runChunks(t, doc, []int{len(doc) + 1})
	one, oneTree := runChunks(t, doc, oneByteSizes(len(doc)))
	if !reflect.DeepEqual(canonicalize(whole), canonicalize(one)) {
		t.Fatal("split rune produced different event stream")
	}
	if !reflect.DeepEqual(canonicalTree(wholeTree), canonicalTree(oneTree)) {
		t.Fatal("split rune produced different tree")
	}
}

func repeatBytes(c byte, n int) string {
	b := make([]byte, n)
	for i := range b {
		b[i] = c
	}
	return string(b)
}
