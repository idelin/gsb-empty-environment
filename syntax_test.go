package kdl

import (
	"reflect"
	"testing"
)

func TestMultilineTabPrefix(t *testing.T) {
	src := "node \"\"\"\n\tline\n\t\"\"\""
	events, err := Collect([]byte(src))
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 3 {
		t.Fatalf("events = %d: %#v", len(events), events)
	}
	got := events[1].Argument.Value.Text
	if got != "line" {
		t.Fatalf("decoded = %q", got)
	}
}

func TestStringEscapes(t *testing.T) {
	src := `node "a\n b\tc\u{1F600}\u0041\\\"\s"`
	events, err := Collect([]byte(src))
	if err != nil {
		t.Fatal(err)
	}
	want := "a\n b\tc😀A\\\" "
	if got := events[1].Argument.Value.Text; got != want {
		t.Fatalf("decoded = %q want %q", got, want)
	}
}

func TestNestedCommentSplits(t *testing.T) {
	src := "a /* /* deep */ still */ b"
	for size := 1; size <= len(src); size++ {
		whole, err := Collect([]byte(src))
		if err != nil {
			t.Fatalf("whole: %v", err)
		}
		got := collectChunks(t, src, fixedChunks(src, size))
		if !reflect.DeepEqual(whole, got) {
			t.Fatalf("size %d mismatch", size)
		}
	}
}
