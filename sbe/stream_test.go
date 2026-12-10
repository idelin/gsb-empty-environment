package sbe_test

import (
	"bytes"
	"io"
	"testing"

	"formal.local/w10b3-2a083e87ec/sbe"
)

func TestStreamTruncationReportsFirstMissingOffset(t *testing.T) {
	fixture := newFixture(t)
	prefix := fixture.v1[:100]

	for _, chunkSize := range []int{1, 2, 7, 32, 4096} {
		recorder := &recordingHandler{}
		parser, err := sbe.NewStream(fixture.schema, recorder, sbe.WithPaths(true))
		if err != nil {
			t.Fatal(err)
		}
		for offset := 0; offset < len(prefix); offset += chunkSize {
			end := offset + chunkSize
			if end > len(prefix) {
				end = len(prefix)
			}
			if _, err := parser.Feed(prefix[offset:end]); err != nil {
				t.Fatalf("chunk %d Feed: %v", chunkSize, err)
			}
		}
		err = parser.Close()
		assertParseError(t, err, sbe.ErrTruncated, 100)
	}
}

func TestDecodeRegistryRoutesSchemaIDs(t *testing.T) {
	fixture := newFixture(t)
	registry := sbe.NewRegistry()
	if err := registry.Add(fixture.schema); err != nil {
		t.Fatal(err)
	}

	recorder := &recordingHandler{}
	if err := sbe.DecodeRegistry(bytes.NewReader(fixture.stream), registry, recorder, sbe.WithPaths(true)); err != nil {
		t.Fatalf("DecodeRegistry: %v", err)
	}
	if len(recorder.events) != 100 {
		t.Fatalf("registry decode produced %d events, expected 100", len(recorder.events))
	}
}

func TestStreamParserAsIOWriter(t *testing.T) {
	fixture := newFixture(t)
	recorder := &recordingHandler{}
	parser, err := sbe.NewStream(fixture.schema, recorder)
	if err != nil {
		t.Fatal(err)
	}
	written, err := io.Copy(parser, bytes.NewReader(fixture.stream))
	if err != nil {
		t.Fatalf("io.Copy: %v", err)
	}
	if written != int64(len(fixture.stream)) {
		t.Fatalf("copied %d bytes, expected %d", written, len(fixture.stream))
	}
	if err := parser.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	if len(recorder.events) != 100 {
		t.Fatalf("writer stream produced %d events, expected 100", len(recorder.events))
	}
}

func TestSchemaGroupMaxCountViolation(t *testing.T) {
	fixture := newFixture(t)
	fixture.schema.Messages[testTemplateID].Groups[0].MaxCount = 2

	var data bytes.Buffer
	putFrame(&data, 47, testTemplateID, testSchemaID, 1)
	data.Write(make([]byte, 47))
	putU16(&data, 20)
	putU16(&data, 3)

	assertParseError(t,
		sbe.Decode(bytes.NewReader(data.Bytes()), fixture.schema, sbe.BaseHandler{}),
		sbe.ErrGroupCountOutOfRange, 57)
}
