package kdl

import (
	"errors"
	"testing"
)

func TestMultilineCRLFNormalization(t *testing.T) {
	src := "node \"\"\"\r\n  alpha\r\n  beta\r\n  \"\"\""
	events, err := Collect([]byte(src))
	if err != nil {
		t.Fatal(err)
	}
	got := events[1].Argument.Value.Text
	if want := "alpha\nbeta"; got != want {
		t.Fatalf("decoded = %q, want %q", got, want)
	}
}

func TestEmptyMultilineString(t *testing.T) {
	src := "node \"\"\"\n\"\"\""
	events, err := Collect([]byte(src))
	if err != nil {
		t.Fatal(err)
	}
	if got := events[1].Argument.Value.Text; got != "" {
		t.Fatalf("empty multiline decoded = %q", got)
	}
}

func TestRawMultilineStringDedent(t *testing.T) {
	src := "node #\"\"\"\n  echo foo\n  echo bar\n  \"\"\"#"
	events, err := Collect([]byte(src))
	if err != nil {
		t.Fatal(err)
	}
	want := "echo foo\necho bar"
	if got := events[1].Argument.Value.Text; got != want {
		t.Fatalf("raw multiline = %q, want %q", got, want)
	}
}

func TestMultilineWhitespaceEscapeExample(t *testing.T) {
	src := "node \"\"\"\nfoo \\\nbar\nbaz\n\\   \"\"\""
	events, err := Collect([]byte(src))
	if err != nil {
		t.Fatalf("legal whitespace escape: %v", err)
	}
	want := "foo bar\nbaz"
	if got := events[1].Argument.Value.Text; got != want {
		t.Fatalf("decoded = %q, want %q", got, want)
	}
}

func TestMultilineWhitespaceEscapeInvalid(t *testing.T) {
	src := "node \"\"\"\nfoo\nbar\\\n\"\"\""
	for size := 1; size <= len(src); size++ {
		parser := NewParser(func(Event) {})
		var err error
		chunks := fixedChunks(src, size)
		for _, chunk := range chunks {
			if feedErr := parser.Feed(chunk); feedErr != nil {
				err = feedErr
				break
			}
		}
		if err == nil {
			err = parser.Close()
		}
		var parseErr *ParseError
		if !errors.As(err, &parseErr) {
			t.Fatalf("size %d: expected ParseError, got %v", size, err)
		}
		if parseErr.Kind != "bad-closing-indent" && parseErr.Kind != "bad-indent" {
			t.Fatalf("size %d kind = %q", size, parseErr.Kind)
		}
	}
}

func TestRawStringVariableHashes(t *testing.T) {
	src := `node #"a"# ##"b " #x"## ###"c""###`
	events, err := Collect([]byte(src))
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 5 {
		t.Fatalf("events = %d", len(events))
	}
	want := []string{"a", `b " #x`, `c"`}
	for i, text := range want {
		if got := events[1+i].Argument.Value.Text; got != text {
			t.Fatalf("arg %d = %q, want %q", i, got, text)
		}
	}
}
