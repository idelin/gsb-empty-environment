package jsonstream_test

import (
	"bytes"
	"errors"
	"math/rand"
	"reflect"
	"testing"

	"formal.local/w09-3405b15eb8"
)

type callbackEvent struct {
	Path  string
	Kind  string
	Text  string
	Value any
}

type eventRecorder struct {
	events []callbackEvent
}

func (r *eventRecorder) stringHandler() jsonstream.StringHandler {
	return func(path []byte, delta []byte) {
		r.events = append(r.events, callbackEvent{
			Path: string(path),
			Kind: "string",
			Text: string(delta),
		})
	}
}

func (r *eventRecorder) scalarHandler() jsonstream.ScalarHandler {
	return func(path []byte, value any) {
		r.events = append(r.events, callbackEvent{
			Path:  string(path),
			Kind:  "scalar",
			Value: value,
		})
	}
}

func newCatchAllExtractor(t *testing.T, recorder *eventRecorder) *jsonstream.Extractor {
	t.Helper()
	extractor := jsonstream.New()
	if err := extractor.OnString("$", recorder.stringHandler()); err != nil {
		t.Fatalf("register root string route: %v", err)
	}
	if err := extractor.OnString("$..*", recorder.stringHandler()); err != nil {
		t.Fatalf("register string route: %v", err)
	}
	if err := extractor.OnScalar("$", recorder.scalarHandler()); err != nil {
		t.Fatalf("register root scalar route: %v", err)
	}
	if err := extractor.OnScalar("$..*", recorder.scalarHandler()); err != nil {
		t.Fatalf("register scalar route: %v", err)
	}
	return extractor
}

func runWholeDocument(t *testing.T, document string) []callbackEvent {
	t.Helper()
	recorder := &eventRecorder{}
	extractor := newCatchAllExtractor(t, recorder)
	if err := extractor.Feed([]byte(document)); err != nil {
		t.Fatalf("whole Feed: %v", err)
	}
	if err := extractor.Close(); err != nil {
		t.Fatalf("whole Close: %v", err)
	}
	return recorder.events
}

func runChunks(t *testing.T, document string, chunks [][]byte) []callbackEvent {
	t.Helper()
	recorder := &eventRecorder{}
	extractor := newCatchAllExtractor(t, recorder)
	for _, chunk := range chunks {
		if err := extractor.Feed(chunk); err != nil {
			t.Fatalf("chunk Feed %q: %v", chunk, err)
		}
	}
	if err := extractor.Close(); err != nil {
		t.Fatalf("chunk Close: %v", err)
	}
	return recorder.events
}

func fixedChunks(document []byte, size int) [][]byte {
	var chunks [][]byte
	for start := 0; start < len(document); start += size {
		end := start + size
		if end > len(document) {
			end = len(document)
		}
		chunks = append(chunks, document[start:end])
	}
	return chunks
}

func randomChunks(document []byte, seed int64, maxSize int) [][]byte {
	rng := rand.New(rand.NewSource(seed))
	var chunks [][]byte
	for start := 0; start < len(document); {
		size := 1 + rng.Intn(maxSize)
		end := start + size
		if end > len(document) {
			end = len(document)
		}
		chunks = append(chunks, document[start:end])
		start = end
	}
	return chunks
}

const streamCorpus = `{
  "ascii": "abc",
  "raw_utf8": "héllo 世界",
  "escapes": "a\b\f\n\r\t\"\\\/\u0041\u00e9",
  "surrogate_pair": "😀\uD83D\uDE00𝄞",
  "split_boundary": "x\uD83D\uDE00y",
  "control_escapes": "\u0000\u001F",
  "numbers": [0, -0, 1, 123, 1.25, 1e3, -2.5E-4, 1000000000000000000000000000000, 1e999],
  "literals": [true, false, null],
  "nested": {"deep": {"key": "值😃"}},
  "items": [{"id": 1, "name": "a"}, {"id": 2, "name": "b\u0042"}],
  "special": {"a.b": "dot", "quote\"key": "q", "emoji🔑": "k"}
}`

func TestChunkingProducesIdenticalCallbackSequence(t *testing.T) {
	document := []byte(streamCorpus)
	want := runWholeDocument(t, streamCorpus)

	strategies := map[string][][]byte{
		"one-byte":        fixedChunks(document, 1),
		"two-byte":        fixedChunks(document, 2),
		"three-byte":      fixedChunks(document, 3),
		"four-byte":       fixedChunks(document, 4),
		"seven-byte":      fixedChunks(document, 7),
		"sixteen-byte":    fixedChunks(document, 16),
		"sixty-four-byte": fixedChunks(document, 64),
	}

	for name, chunks := range strategies {
		t.Run(name, func(t *testing.T) {
			got := runChunks(t, streamCorpus, chunks)
			if !reflect.DeepEqual(want, got) {
				t.Fatalf("callback sequence differs for %s\nwant: %#v\ngot:  %#v", name, want, got)
			}
		})
	}

	for seed := int64(1); seed <= 100; seed++ {
		t.Run("random-"+itoa(seed), func(t *testing.T) {
			chunks := randomChunks(document, seed, 23)
			got := runChunks(t, streamCorpus, chunks)
			if !reflect.DeepEqual(want, got) {
				t.Fatalf("callback sequence differs for random seed %d\nwant: %#v\ngot:  %#v", seed, want, got)
			}
		})
	}
}

func itoa(value int64) string {
	if value == 0 {
		return "0"
	}
	var digits [20]byte
	i := len(digits)
	for value > 0 {
		i--
		digits[i] = byte('0' + value%10)
		value /= 10
	}
	return string(digits[i:])
}

func TestStringRuneIncrementsAreComplete(t *testing.T) {
	document := `{"surrogate_pair":"😀\uD83D\uDE00𝄞","escaped":"\u00e9\uD83D\uDE00"}`

	collect := func(chunkSize int) []string {
		t.Helper()
		extractor := jsonstream.New()
		var increments []string
		if err := extractor.OnString("$.surrogate_pair", func(_ []byte, delta []byte) {
			increments = append(increments, string(delta))
		}); err != nil {
			t.Fatal(err)
		}

		data := []byte(document)
		if chunkSize == 0 {
			if err := extractor.Feed(data); err != nil {
				t.Fatal(err)
			}
		} else {
			for _, chunk := range fixedChunks(data, chunkSize) {
				if err := extractor.Feed(chunk); err != nil {
					t.Fatal(err)
				}
			}
		}
		if err := extractor.Close(); err != nil {
			t.Fatal(err)
		}
		return increments
	}

	want := []string{"😀", "😀", "𝄞"}
	for _, size := range []int{0, 1, 2, 3, 4, 5, 8, 16} {
		if got := collect(size); !reflect.DeepEqual(got, want) {
			t.Fatalf("chunk size %d: got %#v want %#v", size, got, want)
		}
	}

	extractor := jsonstream.New()
	var joined string
	if err := extractor.OnString("$.escaped", func(_ []byte, delta []byte) {
		joined += string(delta)
	}); err != nil {
		t.Fatal(err)
	}
	for _, chunk := range fixedChunks([]byte(document), 1) {
		if err := extractor.Feed(chunk); err != nil {
			t.Fatal(err)
		}
	}
	if err := extractor.Close(); err != nil {
		t.Fatal(err)
	}
	if wantJoined := "é😀"; joined != wantJoined {
		t.Fatalf("decoded join = %q, want %q", joined, wantJoined)
	}
}

func TestScalarCallbackSequence(t *testing.T) {
	document := `{"number":42,"fraction":1.5,"truth":true,"falsehood":false,"nothing":null,"array":[1,2.5]}`
	recorder := &eventRecorder{}
	extractor := newCatchAllExtractor(t, recorder)
	if err := extractor.Feed([]byte(document)); err != nil {
		t.Fatal(err)
	}
	if err := extractor.Close(); err != nil {
		t.Fatal(err)
	}

	want := []callbackEvent{
		{Path: "$.number", Kind: "scalar", Value: float64(42)},
		{Path: "$.fraction", Kind: "scalar", Value: 1.5},
		{Path: "$.truth", Kind: "scalar", Value: true},
		{Path: "$.falsehood", Kind: "scalar", Value: false},
		{Path: "$.nothing", Kind: "scalar", Value: nil},
		{Path: "$.array[0]", Kind: "scalar", Value: float64(1)},
		{Path: "$.array[1]", Kind: "scalar", Value: 2.5},
	}
	if !reflect.DeepEqual(recorder.events, want) {
		t.Fatalf("scalar events mismatch\nwant: %#v\ngot:  %#v", want, recorder.events)
	}
}

func TestPathExpressionRouting(t *testing.T) {
	document := `{
    "a": {"name": "outer-a"},
    "name": "root-name",
    "items": [{"name": "zero"}, {"name": "one"}],
    "dot.key": "bracket"
  }`

	tests := []struct {
		expression string
		wantPaths  []string
	}{
		{expression: "$.name", wantPaths: []string{"$.name"}},
		{expression: "$.a.name", wantPaths: []string{"$.a.name"}},
		{expression: "$..name", wantPaths: []string{"$.a.name", "$.name", "$.items[0].name", "$.items[1].name"}},
		{expression: "$.items[*].name", wantPaths: []string{"$.items[0].name", "$.items[1].name"}},
		{expression: "$.items[1].name", wantPaths: []string{"$.items[1].name"}},
		{expression: `$["dot.key"]`, wantPaths: []string{"$.dot.key"}},
		{expression: "$..*", wantPaths: []string{
			"$.a.name", "$.name", "$.items[0].name", "$.items[1].name", "$.dot.key",
		}},
	}

	for _, tc := range tests {
		t.Run(tc.expression, func(t *testing.T) {
			extractor := jsonstream.New()
			seen := map[string]int{}
			if err := extractor.OnString(tc.expression, func(path []byte, _ []byte) {
				seen[string(path)]++
			}); err != nil {
				t.Fatal(err)
			}
			for _, chunk := range fixedChunks([]byte(document), 3) {
				if err := extractor.Feed(chunk); err != nil {
					t.Fatal(err)
				}
			}
			if err := extractor.Close(); err != nil {
				t.Fatal(err)
			}

			var got []string
			for path := range seen {
				got = append(got, path)
			}
			if !reflect.DeepEqual(sortedStrings(got), sortedStrings(tc.wantPaths)) {
				t.Fatalf("paths = %v, want %v", got, tc.wantPaths)
			}
		})
	}
}

func sortedStrings(values []string) []string {
	result := append([]string(nil), values...)
	for i := 1; i < len(result); i++ {
		for j := i; j > 0 && result[j-1] > result[j]; j-- {
			result[j-1], result[j] = result[j], result[j-1]
		}
	}
	return result
}

type errorCase struct {
	name       string
	data       []byte
	wantOffset int64
}

func errorCases() []errorCase {
	return []errorCase{
		{
			name: "invalid raw utf8 lead",
			data: bytes.Join([][]byte{
				[]byte(`{"a":"`),
				{0xff},
				[]byte(`"}`),
			}, nil),
			wantOffset: 6,
		},
		{
			name: "invalid utf8 continuation",
			data: bytes.Join([][]byte{
				[]byte(`{"a":"`),
				{0xc3},
				[]byte(`("}`),
			}, nil),
			wantOffset: 7,
		},
		{
			name:       "invalid escape character",
			data:       []byte(`{"a":"\x"}`),
			wantOffset: 7,
		},
		{
			name:       "invalid unicode hex",
			data:       []byte(`{"a":"\u12G4"}`),
			wantOffset: 10,
		},
		{
			name:       "unpaired low surrogate",
			data:       []byte(`{"a":"\uDC00"}`),
			wantOffset: 6,
		},
		{
			name:       "invalid second low surrogate",
			data:       []byte(`{"a":"\uD800\uD800"}`),
			wantOffset: 12,
		},
		{
			name:       "trailing garbage",
			data:       []byte(`{}x`),
			wantOffset: 2,
		},
		{
			name:       "second root value",
			data:       []byte(`{}{`),
			wantOffset: 2,
		},
		{
			name:       "trailing object comma",
			data:       []byte(`{"a":1,}`),
			wantOffset: 7,
		},
		{
			name:       "invalid value token",
			data:       []byte(`{"a":x}`),
			wantOffset: 5,
		},
		{
			name:       "truncated utf8 at eof",
			data:       append([]byte(`{"a":"`), 0xc3),
			wantOffset: 6,
		},
		{
			name:       "unterminated string",
			data:       []byte(`{"a":"abc`),
			wantOffset: 9,
		},
		{
			name:       "lone high surrogate at eof",
			data:       []byte(`{"a":"\uD800`),
			wantOffset: 6,
		},
		{
			name:       "truncated unicode escape",
			data:       []byte(`{"a":"\u12`),
			wantOffset: 10,
		},
	}
}

func feedErrorCase(data []byte, chunkSize int) (*jsonstream.ParseError, error) {
	extractor := jsonstream.New()
	var err error
	if chunkSize == 0 {
		err = extractor.Feed(data)
	} else {
		for _, chunk := range fixedChunks(data, chunkSize) {
			if err = extractor.Feed(chunk); err != nil {
				break
			}
		}
	}
	if err == nil {
		err = extractor.Close()
	}
	var parseErr *jsonstream.ParseError
	if errors.As(err, &parseErr) {
		return parseErr, err
	}
	return nil, err
}

func TestParseErrorsAreStableAcrossChunking(t *testing.T) {
	for _, tc := range errorCases() {
		t.Run(tc.name, func(t *testing.T) {
			for _, chunkSize := range []int{0, 1, 2, 3, 5, 8} {
				parseErr, err := feedErrorCase(tc.data, chunkSize)
				if err == nil {
					t.Fatalf("chunkSize %d: expected error", chunkSize)
				}
				if parseErr == nil {
					t.Fatalf("chunkSize %d: error is not *ParseError: %T %v", chunkSize, err, err)
				}
				if parseErr.Offset != tc.wantOffset {
					t.Fatalf("chunkSize %d: offset = %d, want %d; error: %v",
						chunkSize, parseErr.Offset, tc.wantOffset, parseErr)
				}
			}

			for trial := 0; trial < 30; trial++ {
				chunks := randomChunks(tc.data, int64(trial)+100, 7)
				extractor := jsonstream.New()
				var err error
				for _, chunk := range chunks {
					if err = extractor.Feed(chunk); err != nil {
						break
					}
				}
				if err == nil {
					err = extractor.Close()
				}
				parseErr, ok := jsonstream.AsParseError(err)
				if !ok {
					t.Fatalf("random trial %d: expected ParseError, got %v", trial, err)
				}
				if parseErr.Offset != tc.wantOffset {
					t.Fatalf("random trial %d: offset = %d, want %d", trial, parseErr.Offset, tc.wantOffset)
				}
			}
		})
	}
}

func TestResetReusesExtractor(t *testing.T) {
	recorder := &eventRecorder{}
	extractor := newCatchAllExtractor(t, recorder)
	first := []byte(`{"text":"first"}`)
	if err := extractor.Feed(first); err != nil {
		t.Fatal(err)
	}
	if err := extractor.Close(); err != nil {
		t.Fatal(err)
	}
	firstEvents := append([]callbackEvent(nil), recorder.events...)

	extractor.Reset()
	recorder.events = nil
	second := []byte(`{"text":"second"}`)
	if err := extractor.Feed(second); err != nil {
		t.Fatal(err)
	}
	if err := extractor.Close(); err != nil {
		t.Fatal(err)
	}
	if len(recorder.events) == 0 {
		t.Fatal("expected events after Reset")
	}
	if !bytes.Contains([]byte(recorder.events[0].Path), []byte("$.text")) {
		t.Fatalf("unexpected path after reset: %q", recorder.events[0].Path)
	}
	if len(firstEvents) == 0 {
		t.Fatal("first run produced no events")
	}
}
