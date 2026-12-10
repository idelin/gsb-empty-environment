package syslog

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"reflect"
	"strings"
	"sync"
	"testing"
)

var _ io.Writer = (*StreamDecoder)(nil)

func sampleMessages() []string {
	return []string{
		`<165>1 2024-05-06T07:08:09.123456789+08:00 gateway-01 authd 42 secure [exampleSDID@32473 iut="3" eventSource="Application" eventID="1011" escaped="a\"b\\c\]d" spaced="hello world"] login ok user=alice`,
		`<13>1 2024-05-06T07:08:10Z web01 nginx 77 request [meta@1 name="v" quote="x\"y" slash="a\\b" bracket="q\]z"] GET /health 200`,
		`<14>1 2024-05-06T07:08:11Z host app proc msg -`,
		`<132>1 2024-05-06T07:08:12.5+00:00 host2 app2 proc2 msg2 [test@0 k="v"] final line`,
	}
}

func octetFrame(message string) []byte {
	return []byte(fmt.Sprintf("%d %s", len(message), message))
}

func lineFrame(message string) []byte {
	return []byte(message + "\n")
}

func mixedFixture() []byte {
	messages := sampleMessages()
	data := []byte{0xEF, 0xBB, 0xBF}
	data = append(data, octetFrame(messages[0])...)
	data = append(data, lineFrame(messages[1])...)
	data = append(data, octetFrame(messages[2])...)
	data = append(data, append([]byte(messages[3]), '\r', '\n')...)
	return data
}

func fixedParts(data []byte, size int) [][]byte {
	if size <= 0 {
		return [][]byte{data}
	}
	var parts [][]byte
	for start := 0; start < len(data); start += size {
		end := start + size
		if end > len(data) {
			end = len(data)
		}
		parts = append(parts, data[start:end])
	}
	return parts
}

func randomParts(data []byte, rng *rand.Rand) [][]byte {
	var parts [][]byte
	for start := 0; start < len(data); {
		size := 1 + rng.Intn(23)
		end := start + size
		if end > len(data) {
			end = len(data)
		}
		parts = append(parts, data[start:end])
		start = end
	}
	return parts
}

func decodeParts(data []byte, parts [][]byte, options ...Option) ([]*Message, error) {
	decoder := NewStreamDecoder(options...)
	var events []*Message
	for _, part := range parts {
		eventsInChunk, err := decoder.Push(part)
		events = append(events, eventsInChunk...)
		if err != nil {
			return events, err
		}
	}
	return events, decoder.Close()
}

func parseErrorKey(err error) (int64, ErrorCode, string, bool) {
	var parseErr *ParseError
	if !errors.As(err, &parseErr) {
		return 0, "", "", false
	}
	return parseErr.Offset, parseErr.Code, parseErr.Error(), true
}

func assertSameDecode(t *testing.T, data []byte, wantEvents []*Message, wantErr error, options ...Option) {
	t.Helper()
	wantOffset, wantCode, wantText, wantOK := parseErrorKey(wantErr)

	check := func(parts [][]byte, label string) {
		t.Helper()
		gotEvents, gotErr := decodeParts(data, parts, options...)
		normalizeEvents := func(events []*Message) []*Message {
			if len(events) == 0 {
				return nil
			}
			return events
		}
		if !reflect.DeepEqual(normalizeEvents(gotEvents), normalizeEvents(wantEvents)) {
			t.Fatalf("%s: event sequence mismatch\nwant: %#v\ngot:  %#v", label, wantEvents, gotEvents)
		}
		gotOffset, gotCode, gotText, gotOK := parseErrorKey(gotErr)
		if gotOK != wantOK {
			t.Fatalf("%s: error presence mismatch: want %v got %v", label, wantErr, gotErr)
		}
		if wantOK && (gotOffset != wantOffset || gotCode != wantCode || gotText != wantText) {
			t.Fatalf("%s: error mismatch\nwant offset=%d code=%s text=%q\n got offset=%d code=%s text=%q",
				label, wantOffset, wantCode, wantText, gotOffset, gotCode, gotText)
		}
	}

	for cut := 0; cut <= len(data); cut++ {
		check([][]byte{data[:cut], data[cut:]}, fmt.Sprintf("single-cut-%d", cut))
	}
	for size := 1; size <= len(data); size++ {
		check(fixedParts(data, size), fmt.Sprintf("fixed-size-%d", size))
	}
	rng := rand.New(rand.NewSource(20261211))
	for iteration := 0; iteration < 300; iteration++ {
		check(randomParts(data, rng), fmt.Sprintf("random-%d", iteration))
	}
}

func TestParseMixedStreamFieldsAndEscapes(t *testing.T) {
	data := mixedFixture()
	events, err := Parse(data)
	if err != nil {
		t.Fatalf("Parse returned error: %v", err)
	}
	if len(events) != 4 {
		t.Fatalf("expected 4 events, got %d: %#v", len(events), events)
	}

	first := events[0]
	if first.Priority != 165 || first.Facility != 20 || first.Severity != 5 || first.Version != 1 {
		t.Fatalf("unexpected PRI/version: %+v", first)
	}
	if first.Timestamp != "2024-05-06T07:08:09.123456789+08:00" || !first.HasTimestamp {
		t.Fatalf("timestamp not preserved: %q time=%v", first.Timestamp, first.Time)
	}
	if got := first.Time.Format("2006-01-02T15:04:05.999999999Z07:00"); got != "2024-05-06T07:08:09.123456789+08:00" {
		t.Fatalf("parsed timestamp mismatch: %s", got)
	}
	if first.Hostname != "gateway-01" || first.AppName != "authd" || first.ProcID != "42" || first.MsgID != "secure" {
		t.Fatalf("header fields mismatch: %+v", first)
	}
	wantSD := map[string]map[string]string{
		"exampleSDID@32473": {
			"iut":         "3",
			"eventSource": "Application",
			"eventID":     "1011",
			"escaped":     "a\"b\\c]d",
			"spaced":      "hello world",
		},
	}
	if !reflect.DeepEqual(first.StructuredData, wantSD) {
		t.Fatalf("SD dictionary mismatch\nwant: %#v\ngot:  %#v", wantSD, first.StructuredData)
	}
	if first.Message != "login ok user=alice" {
		t.Fatalf("message mismatch: %q", first.Message)
	}
	if first.FrameOffset != 3 || first.MessageOffset != int64(3+len(fmt.Sprint(len(sampleMessages()[0])))+1) {
		t.Fatalf("unexpected offsets: frame=%d message=%d", first.FrameOffset, first.MessageOffset)
	}
	if first.EndOffset != int64(len(octetFrame(sampleMessages()[0]))+3) {
		t.Fatalf("unexpected end offset %d", first.EndOffset)
	}

	second := events[1]
	if second.FrameOffset != first.EndOffset {
		t.Fatalf("second frame starts at %d, expected %d", second.FrameOffset, first.EndOffset)
	}
	if got := second.SD("meta@1"); !reflect.DeepEqual(got, map[string]string{
		"name":    "v",
		"quote":   `x"y`,
		"slash":   `a\b`,
		"bracket": `q]z`,
	}) {
		t.Fatalf("escaped SD values mismatch: %#v", got)
	}
	if second.Message != "GET /health 200" {
		t.Fatalf("second message mismatch: %q", second.Message)
	}

	third := events[2]
	if third.Timestamp != "2024-05-06T07:08:11Z" || third.MsgID != "msg" {
		t.Fatalf("NIL-SD header mismatch: %+v", third)
	}
	if len(third.StructuredData) != 0 || third.Message != "" {
		t.Fatalf("NIL SD should yield empty dictionary and empty body: %+v", third)
	}

	fourth := events[3]
	if fourth.Message != "final line" {
		t.Fatalf("CRLF trailing CR must be framing, message=%q", fourth.Message)
	}
	if fourth.SeverityName() != "warning" || fourth.FacilityName() != "local0" {
		t.Fatalf("names mismatch: %s/%s", fourth.SeverityName(), fourth.FacilityName())
	}
}

func TestChunkEquivalenceValidStream(t *testing.T) {
	data := mixedFixture()
	want, err := Parse(data)
	if err != nil {
		t.Fatalf("whole parse: %v", err)
	}
	assertSameDecode(t, data, want, nil)
}

type oneByteReader struct {
	data []byte
	pos  int
}

func (r *oneByteReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.data) {
		return 0, io.EOF
	}
	if len(p) == 0 {
		return 0, nil
	}
	p[0] = r.data[r.pos]
	r.pos++
	return 1, nil
}

func TestReaderDecodingMatchesPush(t *testing.T) {
	data := mixedFixture()
	want, err := Parse(data)
	if err != nil {
		t.Fatal(err)
	}

	got, err := ReadAll(&oneByteReader{data: data})
	if err != nil {
		t.Fatalf("ReadAll one-byte reader: %v", err)
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("reader events differ from Parse\nwant: %#v\ngot:  %#v", want, got)
	}

	decoder := NewDecoder(bytes.NewReader(data))
	var pulled []*Message
	for {
		message, decodeErr := decoder.Next()
		if errors.Is(decodeErr, io.EOF) {
			break
		}
		if decodeErr != nil {
			t.Fatalf("Next: %v", decodeErr)
		}
		pulled = append(pulled, message)
	}
	if !reflect.DeepEqual(pulled, want) {
		t.Fatalf("Decoder.Next events differ from Parse")
	}
}

func TestMalformedOffsetsAreChunkIndependent(t *testing.T) {
	validPrefix := octetFrame(sampleMessages()[2])
	badEscapeLine := []byte("<13>1 2024-01-01T00:00:00Z h a p m [sd@1 k=\"a\\x\"]\n")
	badUnclosedLine := []byte("<13>1 2024-01-01T00:00:00Z h a p m [sd@1 k=\"value\"\n")
	truncatedEscapeMessage := `<13>1 2024-01-01T00:00:00Z h a p m [sd@1 k="abc\`
	unclosedOctetMessage := `<13>1 2024-01-01T00:00:00Z h a p m [sd@1 k="value"`

	escapeX := bytes.Index(badEscapeLine, []byte(`\x`)) + 1
	unclosedLineBracket := bytes.Index(badUnclosedLine, []byte("["))
	truncatedEscapeBackslash := int64(bytes.Index(octetFrame(truncatedEscapeMessage), []byte(`\`)))
	unclosedOctetBracket := int64(bytes.Index(octetFrame(unclosedOctetMessage), []byte("[")))
	badLengthAfterValid := append(append([]byte{}, validPrefix...), []byte("12xremaining")...)
	badLengthOffset := int64(len(validPrefix) + 2)
	corruptBOM := []byte{0xEF, 'X', '<', '1', '3', '>', '1', ' '}

	cases := []struct {
		name      string
		data      []byte
		options   []Option
		wantCode  ErrorCode
		wantCause error
		wantOff   int64
	}{
		{
			name:      "invalid frame length char",
			data:      []byte("12x" + strings.Repeat("a", 32)),
			wantCode:  CodeInvalidFrameLength,
			wantCause: ErrInvalidFrameLength,
			wantOff:   2,
		},
		{
			name:      "frame length tab separator",
			data:      []byte("12\t" + strings.Repeat("a", 32)),
			wantCode:  CodeInvalidFrameLength,
			wantCause: ErrInvalidFrameLength,
			wantOff:   2,
		},
		{
			name:      "invalid escape after valid frame",
			data:      append(append([]byte{}, validPrefix...), badEscapeLine...),
			wantCode:  CodeInvalidEscape,
			wantCause: ErrInvalidEscape,
			wantOff:   int64(len(validPrefix)) + int64(escapeX),
		},
		{
			name:      "unclosed SD line",
			data:      badUnclosedLine,
			wantCode:  CodeUnclosedStructuredData,
			wantCause: ErrUnclosedStructuredData,
			wantOff:   int64(unclosedLineBracket),
		},
		{
			name:      "truncated escape octet frame",
			data:      octetFrame(truncatedEscapeMessage),
			wantCode:  CodeInvalidEscape,
			wantCause: ErrInvalidEscape,
			wantOff:   truncatedEscapeBackslash,
		},
		{
			name:      "unclosed SD octet frame",
			data:      octetFrame(unclosedOctetMessage),
			wantCode:  CodeUnclosedStructuredData,
			wantCause: ErrUnclosedStructuredData,
			wantOff:   unclosedOctetBracket,
		},
		{
			name:      "invalid length after valid event",
			data:      badLengthAfterValid,
			wantCode:  CodeInvalidFrameLength,
			wantCause: ErrInvalidFrameLength,
			wantOff:   badLengthOffset,
		},
		{
			name:      "corrupt BOM",
			data:      corruptBOM,
			wantCode:  CodeInvalidFraming,
			wantCause: ErrInvalidFraming,
			wantOff:   1,
		},
		{
			name:      "declared length over limit",
			data:      []byte("100 " + strings.Repeat("a", 100)),
			options:   []Option{WithMaxMessageSize(16)},
			wantCode:  CodeFrameTooLarge,
			wantCause: ErrFrameTooLarge,
			wantOff:   2,
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			wholeEvents, wholeErr := Parse(tc.data, tc.options...)
			if wholeErr == nil {
				t.Fatalf("expected error, events=%#v", wholeEvents)
			}
			var parseErr *ParseError
			if !errors.As(wholeErr, &parseErr) {
				t.Fatalf("expected *ParseError, got %T: %v", wholeErr, wholeErr)
			}
			if parseErr.Code != tc.wantCode || parseErr.Offset != tc.wantOff {
				t.Fatalf("whole error = %s offset %d, want code %s offset %d",
					parseErr.Code, parseErr.Offset, tc.wantCode, tc.wantOff)
			}
			if !errors.Is(wholeErr, tc.wantCause) {
				t.Fatalf("error %v does not wrap %v", wholeErr, tc.wantCause)
			}
			assertSameDecode(t, tc.data, wholeEvents, wholeErr, tc.options...)
		})
	}
}

func TestParseMessageDirect(t *testing.T) {
	message := sampleMessages()[0]
	event, err := ParseMessage([]byte(message))
	if err != nil {
		t.Fatal(err)
	}
	if event.Priority != 165 || event.Timestamp == "" || len(event.StructuredData) != 1 {
		t.Fatalf("unexpected direct event: %+v", event)
	}
	if got := event.SD("exampleSDID@32473")["escaped"]; got != "a\"b\\c]d" {
		t.Fatalf("escape decode mismatch: %q", got)
	}

	if _, err := ParseMessage([]byte("<13>1 2024-01-01T00:00:00Z h a p m [x k=\"\\q\"]")); !errors.Is(err, ErrInvalidEscape) {
		t.Fatalf("expected invalid escape, got %v", err)
	}
}

func TestMaxMessageSizeBound(t *testing.T) {
	data := octetFrame(strings.Repeat("x", 128))
	_, err := Parse(data, WithMaxMessageSize(32))
	if !errors.Is(err, ErrFrameTooLarge) {
		t.Fatalf("expected frame too large, got %v", err)
	}
	var parseErr *ParseError
	if errors.As(err, &parseErr) && parseErr.Offset != 2 {
		t.Fatalf("expected size violation at third length digit offset 2, got %d", parseErr.Offset)
	}

	if _, err := ParseMessage([]byte(strings.Repeat("y", 64)), WithMaxMessageSize(32)); !errors.Is(err, ErrFrameTooLarge) {
		t.Fatalf("direct message limit: %v", err)
	}
}

func TestRandomBytesAndChunksDoNotPanic(t *testing.T) {
	rng := rand.New(rand.NewSource(99))
	for iteration := 0; iteration < 2000; iteration++ {
		data := make([]byte, rng.Intn(512))
		if _, err := rng.Read(data); err != nil {
			t.Fatal(err)
		}
		decoder := NewStreamDecoder()
		for _, part := range randomParts(data, rng) {
			_, _ = decoder.Push(part)
		}
		_ = decoder.Close()
	}
}

func TestConcurrentDecoders(t *testing.T) {
	data := mixedFixture()
	var wg sync.WaitGroup
	for goroutine := 0; goroutine < 64; goroutine++ {
		wg.Add(1)
		go func(seed int) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(int64(seed)))
			for iteration := 0; iteration < 25; iteration++ {
				events, err := decodeParts(data, randomParts(data, rng))
				if err != nil {
					t.Errorf("seed %d iteration %d: %v", seed, iteration, err)
					return
				}
				if len(events) != 4 {
					t.Errorf("seed %d iteration %d: got %d events", seed, iteration, len(events))
					return
				}
				if events[0].StructuredData["exampleSDID@32473"]["escaped"] != "a\"b\\c]d" {
					t.Errorf("seed %d: escaped dictionary corrupted", seed)
				}
			}
		}(goroutine)
	}
	wg.Wait()
}

func BenchmarkPushMixedStream(b *testing.B) {
	data := mixedFixture()
	parts := fixedParts(data, 64)
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for iteration := 0; iteration < b.N; iteration++ {
		decoder := NewStreamDecoder()
		var count int
		for _, part := range parts {
			events, err := decoder.Push(part)
			if err != nil {
				b.Fatal(err)
			}
			count += len(events)
		}
		if count != 4 {
			b.Fatalf("count=%d", count)
		}
	}
}

func TestTimestampFractionAcrossEverySplit(t *testing.T) {
	message := `<13>1 2026-12-11T08:30:45.0123456789+08:00 host app proc id [x@1 p="v"] body`
	data := octetFrame(message)
	want, err := Parse(data)
	if err != nil {
		t.Fatal(err)
	}
	if want[0].Timestamp != "2026-12-11T08:30:45.0123456789+08:00" {
		t.Fatalf("timestamp changed: %q", want[0].Timestamp)
	}
	for size := 1; size <= len(data); size++ {
		got, err := decodeParts(data, fixedParts(data, size))
		if err != nil {
			t.Fatalf("size %d: %v", size, err)
		}
		if got[0].Timestamp != want[0].Timestamp || !got[0].Time.Equal(want[0].Time) {
			t.Fatalf("size %d timestamp mismatch: %q %v vs %q %v",
				size, got[0].Timestamp, got[0].Time, want[0].Timestamp, want[0].Time)
		}
	}
}

func TestEventTimeLocationPreserved(t *testing.T) {
	event, err := ParseMessage([]byte(sampleMessages()[0]))
	if err != nil {
		t.Fatal(err)
	}
	_, offset := event.Time.Zone()
	if offset != 8*3600 {
		t.Fatalf("time zone offset = %d, want 28800", offset)
	}
}

func TestRFC5424MessageBOMInsideMSG(t *testing.T) {
	bom := []byte{0xEF, 0xBB, 0xBF}
	messageBytes := append([]byte(`<13>1 2026-12-11T08:30:45Z host app proc id [x@1 p="v"] `), bom...)
	messageBytes = append(messageBytes, []byte("Grüße ✓")...)
	data := octetFrame(string(messageBytes))

	want, err := Parse(data)
	if err != nil {
		t.Fatal(err)
	}
	wantMessage := string(bom) + "Grüße ✓"
	if want[0].Message != wantMessage {
		t.Fatalf("MSG BOM/body mismatch: %q", want[0].Message)
	}
	assertSameDecode(t, data, want, nil)

	for size := 1; size <= len(data); size++ {
		got, err := decodeParts(data, fixedParts(data, size))
		if err != nil {
			t.Fatalf("size %d: %v", size, err)
		}
		if got[0].Message != wantMessage {
			t.Fatalf("size %d changed MSG BOM/body: %q", size, got[0].Message)
		}
	}
}
