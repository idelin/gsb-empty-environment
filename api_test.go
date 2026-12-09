package kdl

import (
	"io"
	"reflect"
	"strings"
	"testing"
)

func TestParseReaderAndWriterEquivalence(t *testing.T) {
	src := "root type=value { child 1 \"two\" }\n"
	whole, err := Collect([]byte(src))
	if err != nil {
		t.Fatal(err)
	}

	readerCollector := &EventCollector{}
	if err := ParseReader(strings.NewReader(src), readerCollector.Handle); err != nil {
		t.Fatalf("ParseReader: %v", err)
	}
	if !reflect.DeepEqual(whole, readerCollector.Events) {
		t.Fatal("ParseReader events differ")
	}

	writerCollector := &EventCollector{}
	parser := NewParser(writerCollector.Handle)
	if _, err := io.Copy(parser, strings.NewReader(src)); err != nil {
		t.Fatalf("io.Copy: %v", err)
	}
	if err := parser.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	if !reflect.DeepEqual(whole, writerCollector.Events) {
		t.Fatal("Writer events differ")
	}
}

func TestEmptyDocument(t *testing.T) {
	events, err := Collect(nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 0 {
		t.Fatalf("empty document events = %#v", events)
	}
	if _, err := ParseDocument(nil); err != nil {
		t.Fatal(err)
	}
}
