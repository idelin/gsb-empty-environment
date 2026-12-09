package kdl

import (
	"reflect"
	"strings"
	"testing"
)

func TestConsecutiveNestedBraces(t *testing.T) {
	src := "a { b { c { d } } }"
	events, err := Collect([]byte(src))
	if err != nil {
		t.Fatalf("consecutive braces: %v", err)
	}
	var starts, ends []string
	for _, event := range events {
		switch event.Kind {
		case EventNodeStart:
			starts = append(starts, event.Node.Name)
		case EventNodeEnd:
			ends = append(ends, event.NodeEnd.Name)
		}
	}
	wantStarts := []string{"a", "b", "c", "d"}
	if strings.Join(starts, ",") != strings.Join(wantStarts, ",") {
		t.Fatalf("starts = %v", starts)
	}
	wantEnds := []string{"d", "c", "b", "a"}
	if strings.Join(ends, ",") != strings.Join(wantEnds, ",") {
		t.Fatalf("ends = %v", ends)
	}
}

func TestDeepNestingStreamingStack(t *testing.T) {
	depth := 5000
	src := strings.Repeat("a { ", depth) + strings.Repeat("}", depth)
	starts := 0
	ends := 0
	maxDepth := 0
	parser := NewParser(func(event Event) {
		switch event.Kind {
		case EventNodeStart:
			starts++
			if event.Depth > maxDepth {
				maxDepth = event.Depth
			}
		case EventNodeEnd:
			ends++
		}
	})
	if err := parser.Feed([]byte(src)); err != nil {
		t.Fatalf("deep feed: %v", err)
	}
	if err := parser.Close(); err != nil {
		t.Fatalf("deep close: %v", err)
	}
	if starts != depth || ends != depth || maxDepth != depth {
		t.Fatalf("starts=%d ends=%d maxDepth=%d want %d", starts, ends, maxDepth, depth)
	}
}

func TestConsecutiveBracesChunkEquivalence(t *testing.T) {
	src := "a { b { c { d } } }"
	whole, err := Collect([]byte(src))
	if err != nil {
		t.Fatal(err)
	}
	for size := 1; size <= len(src); size++ {
		got := collectChunks(t, src, fixedChunks(src, size))
		if !reflect.DeepEqual(whole, got) {
			t.Fatalf("chunk size %d differs", size)
		}
	}
}
