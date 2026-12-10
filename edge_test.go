package syslog

import (
	"bytes"
	"errors"
	"io"
	"reflect"
	"testing"
)

func TestEmptyStream(t *testing.T) {
	events, err := Parse(nil)
	if err != nil || len(events) != 0 {
		t.Fatalf("Parse(nil) = %d events, err=%v", len(events), err)
	}

	events, err = ReadAll(bytes.NewReader(nil))
	if err != nil || len(events) != 0 {
		t.Fatalf("ReadAll(empty) = %d events, err=%v", len(events), err)
	}
}

func TestTruncatedStreamsReportDeterministicOffsets(t *testing.T) {
	t.Run("partial length", func(t *testing.T) {
		decoder := NewStreamDecoder()
		if _, err := decoder.Push([]byte("123")); err != nil {
			t.Fatal(err)
		}
		err := decoder.Close()
		var parseErr *ParseError
		if !errors.As(err, &parseErr) || !errors.Is(err, ErrInvalidFrameLength) {
			t.Fatalf("expected invalid length, got %v", err)
		}
		if parseErr.Offset != 0 || parseErr.Code != CodeInvalidFrameLength {
			t.Fatalf("unexpected error: %+v", parseErr)
		}
	})

	t.Run("partial octet payload", func(t *testing.T) {
		decoder := NewStreamDecoder()
		data := []byte("20 <13>1 2024")
		if _, err := decoder.Push(data); err != nil {
			t.Fatal(err)
		}
		err := decoder.Close()
		var parseErr *ParseError
		if !errors.As(err, &parseErr) || !errors.Is(err, ErrTruncatedStream) {
			t.Fatalf("expected truncated stream, got %v", err)
		}
		if parseErr.Offset != int64(len(data)) || parseErr.Code != CodeTruncatedStream {
			t.Fatalf("unexpected error: %+v", parseErr)
		}
	})

	t.Run("missing line delimiter", func(t *testing.T) {
		message := `<13>1 2024-01-01T00:00:00Z h a p m -`
		decoder := NewStreamDecoder()
		if _, err := decoder.Push([]byte(message)); err != nil {
			t.Fatal(err)
		}
		err := decoder.Close()
		if !errors.Is(err, ErrTruncatedStream) {
			t.Fatalf("expected missing LF error, got %v", err)
		}
	})

	t.Run("partial BOM", func(t *testing.T) {
		decoder := NewStreamDecoder()
		if _, err := decoder.Push([]byte{0xEF, 0xBB}); err != nil {
			t.Fatal(err)
		}
		err := decoder.Close()
		var parseErr *ParseError
		if !errors.As(err, &parseErr) || parseErr.Offset != 0 {
			t.Fatalf("expected truncated BOM at offset 0, got %v", err)
		}
	})
}

func TestWriterAndFeedAliases(t *testing.T) {
	data := mixedFixture()
	decoder := NewStreamDecoder()
	written, err := decoder.Write(data)
	if err != nil || written != len(data) {
		t.Fatalf("Write = (%d, %v), want (%d, nil)", written, err, len(data))
	}
	if err := decoder.Close(); err != nil {
		t.Fatal(err)
	}

	feedDecoder := NewStreamDecoder()
	events, err := feedDecoder.Feed(octetFrame(sampleMessages()[2]))
	if err != nil || len(events) != 1 {
		t.Fatalf("Feed = %d events, err=%v", len(events), err)
	}
	if err := feedDecoder.Close(); err != nil {
		t.Fatal(err)
	}
}

func TestMultipleSDElementsAndEscapes(t *testing.T) {
	message := `<13>1 2024-01-01T00:00:00Z h a p m [a@1 k="v"][b@2 x="y\"z" q="a\]b\\c"] body`
	event, err := ParseMessage([]byte(message))
	if err != nil {
		t.Fatal(err)
	}
	want := map[string]map[string]string{
		"a@1": {"k": "v"},
		"b@2": {
			"x": `y"z`,
			"q": "a]b\\c",
		},
	}
	if !reflect.DeepEqual(event.StructuredData, want) {
		t.Fatalf("SD mismatch\nwant: %#v\ngot:  %#v", want, event.StructuredData)
	}
	if event.Message != "body" {
		t.Fatalf("message = %q", event.Message)
	}
}

func TestDecoderRemainsTerminalAfterParseError(t *testing.T) {
	decoder := NewStreamDecoder()
	if _, err := decoder.Push([]byte("12x")); !errors.Is(err, ErrInvalidFrameLength) {
		t.Fatalf("first Push error = %v", err)
	}
	if _, err := decoder.Push([]byte("more bytes")); !errors.Is(err, ErrInvalidFrameLength) {
		t.Fatalf("subsequent Push should return terminal error, got %v", err)
	}
	if err := decoder.Close(); !errors.Is(err, ErrInvalidFrameLength) {
		t.Fatalf("Close should retain terminal error, got %v", err)
	}
}

func TestPullDecoderDecodeAlias(t *testing.T) {
	data := lineFrame(sampleMessages()[0])
	decoder := NewDecoder(bytes.NewReader(data))
	event, err := decoder.Decode()
	if err != nil {
		t.Fatal(err)
	}
	if event.Priority != 165 || event.Message == "" {
		t.Fatalf("unexpected event: %+v", event)
	}
	if _, err := decoder.Decode(); !errors.Is(err, io.EOF) {
		t.Fatalf("second Decode = %v, want io.EOF", err)
	}
}

func TestTruncatedErrorsChunkIndependent(t *testing.T) {
	missingLine := sampleMessages()[2]
	cases := []struct {
		name string
		data []byte
		code ErrorCode
		off  int64
	}{
		{name: "partial length", data: []byte("123"), code: CodeInvalidFrameLength, off: 0},
		{name: "partial octet payload", data: []byte("20 <13>1 2024"), code: CodeTruncatedStream, off: 13},
		{name: "missing LF", data: []byte(missingLine), code: CodeTruncatedStream, off: int64(len(missingLine))},
		{name: "partial BOM", data: []byte{0xEF, 0xBB}, code: CodeTruncatedStream, off: 0},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			wantEvents, wantErr := Parse(tc.data)
			if wantErr == nil {
				t.Fatalf("expected truncation error")
			}
			var parseErr *ParseError
			if !errors.As(wantErr, &parseErr) || parseErr.Code != tc.code || parseErr.Offset != tc.off {
				t.Fatalf("whole error = %v", wantErr)
			}
			assertSameDecode(t, tc.data, wantEvents, wantErr)
		})
	}
}
