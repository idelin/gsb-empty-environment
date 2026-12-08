package openmetrics_test

import (
	"errors"
	"fmt"
	"math"
	"math/rand"
	"reflect"
	"strings"
	"sync/atomic"
	"testing"

	"formal.local/w09-81291331d6"
)

const validDocument = `# TYPE demo_counter counter
# HELP demo_counter A demo counter with "quotes" and path C:\\logs\\app first\nline.
# UNIT demo_counter total
demo_counter{cpu="0", mode="idle", path="C:\\logs\\app", phrase="say \"hi\"", escaped="a\nb\tc"} 1234.5e3 1700000000.25
demo_gauge{zone="cn-east"} -1.25E-2
# TYPE demo_histogram histogram
# HELP demo_histogram histogram family
demo_histogram_bucket{le="0.1"} 7
demo_histogram_sum 12.5
demo_histogram_count 3
demo_exemplar{code="200"} 42 1700000001 # {trace="abc\"def", path="x\\y"} 1.5e-2 1700000002
# EOF
`

func TestParseValidDocument(t *testing.T) {
	result := openmetrics.ParseBytes([]byte(validDocument))
	if len(result.Errors) != 0 {
		t.Fatalf("unexpected errors: %#v", result.Errors)
	}
	if len(result.Metadata) != 6 {
		t.Fatalf("metadata count = %d, want 6: %#v", len(result.Metadata), result.Metadata)
	}
	if result.Metadata[1].Text != "A demo counter with \"quotes\" and path C:\\logs\\app first\nline." {
		t.Fatalf("decoded HELP text = %q", result.Metadata[1].Text)
	}
	if len(result.Samples) != 6 {
		t.Fatalf("sample count = %d, want 6: %#v", len(result.Samples), result.Samples)
	}

	first := result.Samples[0]
	if first.Name != "demo_counter" || first.LineNumber != 4 {
		t.Fatalf("unexpected first sample: %#v", first)
	}
	if first.FamilyType != "counter" {
		t.Fatalf("FamilyType = %q, want counter", first.FamilyType)
	}
	if first.Value != 1234500 || !first.HasTimestamp || first.Timestamp != 1700000000.25 {
		t.Fatalf("unexpected value/timestamp: %#v", first)
	}
	if value, ok := first.LabelValue("path"); !ok || value != `C:\logs\app` {
		t.Fatalf("path label = %q, %v", value, ok)
	}
	if value, ok := first.LabelValue("phrase"); !ok || value != `say "hi"` {
		t.Fatalf("phrase label = %q, %v", value, ok)
	}
	if value, ok := first.LabelValue("escaped"); !ok || value != "a\nb\tc" {
		t.Fatalf("escaped label = %q, %v", value, ok)
	}

	gauge := result.Samples[1]
	if gauge.Value != -0.0125 {
		t.Fatalf("gauge value = %v, want -0.0125", gauge.Value)
	}

	for index, name := range []string{
		"demo_histogram_bucket",
		"demo_histogram_sum",
		"demo_histogram_count",
	} {
		sample := result.Samples[2+index]
		if sample.Name != name || sample.FamilyType != "histogram" {
			t.Fatalf("sample %d = %#v", index, sample)
		}
	}

	exemplarSample := result.Samples[5]
	if exemplarSample.Exemplar == nil {
		t.Fatal("missing exemplar")
	}
	exemplar := exemplarSample.Exemplar
	if exemplar.Value != 0.015 || !exemplar.HasTimestamp || exemplar.Timestamp != 1700000002 {
		t.Fatalf("unexpected exemplar: %#v", exemplar)
	}
	if value, _ := exemplar.LabelValue("trace"); value != `abc"def` {
		t.Fatalf("exemplar trace = %q", value)
	}
	if value, _ := exemplar.LabelValue("path"); value != `x\y` {
		t.Fatalf("exemplar path = %q", value)
	}

	if result.Metadata[5].Kind != openmetrics.MetadataEOF {
		t.Fatalf("last metadata = %#v, want EOF", result.Metadata[5])
	}
}

func TestLineDiagnosticsOffsetsAndRecovery(t *testing.T) {
	longLine := strings.Repeat("z", openmetrics.DefaultMaxLineBytes+16)
	input := strings.Join([]string{
		"this line is broken",
		"after_bad 1",
		"# TYPE family_a gauge",
		"# TYPE family_a counter",
		`dup_label{k="1", k="2"} 1`,
		longLine,
		"after_long 2",
		"# EOF",
		"",
	}, "\n")

	result := openmetrics.ParseBytes([]byte(input))
	if len(result.Errors) != 4 {
		t.Fatalf("error count = %d, want 4: %#v", len(result.Errors), result.Errors)
	}

	wantKinds := []openmetrics.ErrorKind{
		openmetrics.ErrorInvalidNumber,
		openmetrics.ErrorTypeConflict,
		openmetrics.ErrorDuplicateLabel,
		openmetrics.ErrorLineTooLong,
	}
	for index, wantKind := range wantKinds {
		if result.Errors[index].Kind != wantKind {
			t.Fatalf("error %d kind = %q, want %q: %#v", index, result.Errors[index].Kind, wantKind, result.Errors[index])
		}
	}

	expectedLines := []int64{1, 4, 5, 6}
	for index, lineNumber := range expectedLines {
		start, end := lineBounds(t, input, int(lineNumber))
		err := result.Errors[index]
		if err.StartOffset != start || err.EndOffset != end || err.LineNumber != lineNumber {
			t.Fatalf("error %d range = (%d,%d) line %d; want (%d,%d) line %d",
				index, err.StartOffset, err.EndOffset, err.LineNumber, start, end, lineNumber)
		}
	}

	overflow := result.Errors[3]
	if !errors.Is(overflow, openmetrics.ErrLineTooLong) {
		t.Fatalf("overflow error does not wrap ErrLineTooLong: %#v", overflow)
	}
	overflowStart, _ := lineBounds(t, input, 6)
	if overflow.Offset != overflowStart+openmetrics.DefaultMaxLineBytes || overflow.Column != openmetrics.DefaultMaxLineBytes+1 {
		t.Fatalf("overflow position = offset %d column %d", overflow.Offset, overflow.Column)
	}
	if !errors.Is(result.Errors[1], openmetrics.ErrTypeConflict) {
		t.Fatalf("conflict does not wrap ErrTypeConflict: %#v", result.Errors[1])
	}

	if len(result.Samples) != 2 {
		t.Fatalf("recovered sample count = %d, want 2: %#v", len(result.Samples), result.Samples)
	}
	if result.Samples[0].Name != "after_bad" || result.Samples[0].Value != 1 {
		t.Fatalf("first recovered sample = %#v", result.Samples[0])
	}
	if result.Samples[1].Name != "after_long" || result.Samples[1].Value != 2 {
		t.Fatalf("second recovered sample = %#v", result.Samples[1])
	}

	oneByte := streamChunks(t, input, 1)
	if !reflect.DeepEqual(canonicalize(result), oneByte) {
		t.Fatalf("default-limit diagnostic input differs under one-byte chunking:\nwant %#v\ngot  %#v", canonicalize(result), oneByte)
	}
}

func TestMaxLineBoundary(t *testing.T) {
	const maxLineBytes = 32
	paddingLength := maxLineBytes - 9
	exactInput := fmt.Sprintf("m{l=%q} 1\n", strings.Repeat("a", paddingLength))
	result := openmetrics.ParseBytes([]byte(exactInput), openmetrics.WithMaxLineBytes(maxLineBytes))
	if len(result.Errors) != 0 {
		t.Fatalf("exact limit produced errors: %#v", result.Errors)
	}
	if len(result.Samples) != 1 || len(result.Samples[0].Labels) != 1 || result.Samples[0].Labels[0].Value != strings.Repeat("a", paddingLength) {
		t.Fatalf("unexpected exact-limit result: %#v", result)
	}

	overInput := fmt.Sprintf("m{l=%q} 1\nafter_limit 1\n", strings.Repeat("a", paddingLength+1))
	result = openmetrics.ParseBytes([]byte(overInput), openmetrics.WithMaxLineBytes(maxLineBytes))
	if len(result.Errors) != 1 || result.Errors[0].Kind != openmetrics.ErrorLineTooLong {
		t.Fatalf("over-limit result = %#v", result.Errors)
	}
	if len(result.Samples) != 1 || result.Samples[0].Name != "after_limit" {
		t.Fatalf("recovery after over-limit line failed: %#v", result.Samples)
	}
	start, end := lineBounds(t, overInput, 1)
	if result.Errors[0].StartOffset != start || result.Errors[0].EndOffset != end {
		t.Fatalf("over-limit range = (%d,%d), want (%d,%d)", result.Errors[0].StartOffset, result.Errors[0].EndOffset, start, end)
	}
}

type canonicalResult struct {
	Samples  []canonicalSample
	Metadata []canonicalMetadata
	Errors   []canonicalError
}

type canonicalSample struct {
	Name          string
	Labels        [][2]string
	ValueBits     uint64
	HasTimestamp  bool
	TimestampBits uint64
	Exemplar      *canonicalExemplar
	FamilyType    string
	LineNumber    int64
	StartOffset   int64
	EndOffset     int64
}

type canonicalExemplar struct {
	Labels        [][2]string
	ValueBits     uint64
	HasTimestamp  bool
	TimestampBits uint64
}

type canonicalMetadata struct {
	Kind        string
	Family      string
	Type        string
	Text        string
	LineNumber  int64
	StartOffset int64
	EndOffset   int64
}

type canonicalError struct {
	Kind        string
	LineNumber  int64
	StartOffset int64
	EndOffset   int64
	Offset      int64
	Column      int
	Message     string
}

func canonicalize(result openmetrics.Result) canonicalResult {
	canonical := canonicalResult{
		Samples:  make([]canonicalSample, 0, len(result.Samples)),
		Metadata: make([]canonicalMetadata, 0, len(result.Metadata)),
		Errors:   make([]canonicalError, 0, len(result.Errors)),
	}
	for _, sample := range result.Samples {
		cs := canonicalSample{
			Name:          sample.Name,
			Labels:        canonicalLabels(sample.Labels),
			ValueBits:     math.Float64bits(sample.Value),
			HasTimestamp:  sample.HasTimestamp,
			TimestampBits: math.Float64bits(sample.Timestamp),
			FamilyType:    sample.FamilyType,
			LineNumber:    sample.LineNumber,
			StartOffset:   sample.StartOffset,
			EndOffset:     sample.EndOffset,
		}
		if sample.Exemplar != nil {
			cs.Exemplar = &canonicalExemplar{
				Labels:        canonicalLabels(sample.Exemplar.Labels),
				ValueBits:     math.Float64bits(sample.Exemplar.Value),
				HasTimestamp:  sample.Exemplar.HasTimestamp,
				TimestampBits: math.Float64bits(sample.Exemplar.Timestamp),
			}
		}
		canonical.Samples = append(canonical.Samples, cs)
	}
	for _, metadata := range result.Metadata {
		canonical.Metadata = append(canonical.Metadata, canonicalMetadata{
			Kind:        metadata.Kind.String(),
			Family:      metadata.Family,
			Type:        metadata.Type,
			Text:        metadata.Text,
			LineNumber:  metadata.LineNumber,
			StartOffset: metadata.StartOffset,
			EndOffset:   metadata.EndOffset,
		})
	}
	for _, lineError := range result.Errors {
		canonical.Errors = append(canonical.Errors, canonicalError{
			Kind:        string(lineError.Kind),
			LineNumber:  lineError.LineNumber,
			StartOffset: lineError.StartOffset,
			EndOffset:   lineError.EndOffset,
			Offset:      lineError.Offset,
			Column:      lineError.Column,
			Message:     lineError.Message,
		})
	}
	return canonical
}

func canonicalLabels(labels []openmetrics.Label) [][2]string {
	canonicalLabels := make([][2]string, 0, len(labels))
	for _, label := range labels {
		canonicalLabels = append(canonicalLabels, [2]string{label.Name, label.Value})
	}
	return canonicalLabels
}

var equivalenceDocument = strings.Join([]string{
	`# TYPE eq_counter counter`,
	`# HELP eq_counter equivalence document`,
	`eq_counter{id="1",p="a\\b",q="x\"y",n="l\nk"} 1.25e-3 1700000000`,
	`eq_gauge{x="y"} -2E+2`,
	`utf8_metric{city="上海"} 1`,
	`eq_hist_bucket{le="1"} 1`,
	`eq_hist_sum 2.5`,
	`eq_hist_count 2`,
	`eq_ex{z="q\"r"} 7 1700000001 # {t="a\\b"} 0.5e1`,
	`bad number line`,
	`dup{k="1",k="2"} 1`,
	`# TYPE eq_conflict gauge`,
	`# TYPE eq_conflict counter`,
	`label_escape{q="\q"} 1`,
	`unclosed{q="abc`,
	"long_eq{note=\"" + strings.Repeat("x", 200) + "\"} 1",
	`after_long_eq 3`,
	`# EOF`,
	"",
}, "\n")

func streamChunks(t *testing.T, input string, chunkSize int, options ...openmetrics.Option) canonicalResult {
	t.Helper()
	parser := openmetrics.NewParser(options...)
	var merged openmetrics.Result
	for start := 0; start < len(input); start += chunkSize {
		end := start + chunkSize
		if end > len(input) {
			end = len(input)
		}
		chunkResult := parser.Feed([]byte(input[start:end]))
		merged.Samples = append(merged.Samples, chunkResult.Samples...)
		merged.Metadata = append(merged.Metadata, chunkResult.Metadata...)
		merged.Errors = append(merged.Errors, chunkResult.Errors...)
	}
	tail := parser.Finish()
	merged.Samples = append(merged.Samples, tail.Samples...)
	merged.Metadata = append(merged.Metadata, tail.Metadata...)
	merged.Errors = append(merged.Errors, tail.Errors...)
	return canonicalize(merged)
}

func TestChunkSplittingEquivalence(t *testing.T) {
	options := []openmetrics.Option{openmetrics.WithMaxLineBytes(128)}
	want := canonicalize(openmetrics.ParseBytes([]byte(equivalenceDocument), options...))

	for _, chunkSize := range []int{1, 2, 3, 5, 7, 13, 64, 128, 4096} {
		got := streamChunks(t, equivalenceDocument, chunkSize, options...)
		if !reflect.DeepEqual(want, got) {
			t.Fatalf("fixed chunk size %d mismatch\nwant: %#v\ngot:  %#v", chunkSize, want, got)
		}
	}

	rng := rand.New(rand.NewSource(81291331))
	for iteration := 0; iteration < 64; iteration++ {
		parser := openmetrics.NewParser(options...)
		var merged openmetrics.Result
		for start := 0; start < len(equivalenceDocument); {
			chunkSize := 1 + rng.Intn(97)
			end := start + chunkSize
			if end > len(equivalenceDocument) {
				end = len(equivalenceDocument)
			}
			chunkResult := parser.Feed([]byte(equivalenceDocument[start:end]))
			merged.Samples = append(merged.Samples, chunkResult.Samples...)
			merged.Metadata = append(merged.Metadata, chunkResult.Metadata...)
			merged.Errors = append(merged.Errors, chunkResult.Errors...)
			start = end
		}
		tail := parser.Finish()
		merged.Samples = append(merged.Samples, tail.Samples...)
		merged.Metadata = append(merged.Metadata, tail.Metadata...)
		merged.Errors = append(merged.Errors, tail.Errors...)
		got := canonicalize(merged)
		if !reflect.DeepEqual(want, got) {
			t.Fatalf("random chunk iteration %d mismatch\nwant: %#v\ngot:  %#v", iteration, want, got)
		}
	}
}

func TestCRLFAndUnterminatedFinalLine(t *testing.T) {
	input := "metric_a{l=\"x\"} 1 100\r\nmetric_b 2\r\n# EOF"
	whole := canonicalize(openmetrics.ParseBytes([]byte(input)))
	oneByte := streamChunks(t, input, 1)
	if !reflect.DeepEqual(whole, oneByte) {
		t.Fatalf("CRLF one-byte mismatch\nwant: %#v\ngot:  %#v", whole, oneByte)
	}
	result := openmetrics.ParseBytes([]byte(input))
	if len(result.Errors) != 0 || len(result.Samples) != 2 || len(result.Metadata) != 1 {
		t.Fatalf("unexpected CRLF result: %#v", result)
	}
	if result.Samples[0].EndOffset != int64(len("metric_a{l=\"x\"} 1 100\r\n")) {
		t.Fatalf("first sample end = %d", result.Samples[0].EndOffset)
	}
	if result.Metadata[0].EndOffset != int64(len(input)) {
		t.Fatalf("EOF end = %d, want %d", result.Metadata[0].EndOffset, len(input))
	}
}

func TestStreamingHandlersCountLinesWithoutRetainingSamples(t *testing.T) {
	var samples, metadata, errors int64
	parser := openmetrics.NewParser(
		openmetrics.WithSampleHandler(func(openmetrics.Sample) { atomic.AddInt64(&samples, 1) }),
		openmetrics.WithMetadataHandler(func(openmetrics.Metadata) { atomic.AddInt64(&metadata, 1) }),
		openmetrics.WithLineErrorHandler(func(openmetrics.LineError) { atomic.AddInt64(&errors, 1) }),
	)
	line := []byte("stream_metric{node=\"node-0\"} 1.25e3 1700000000\n")
	for i := 0; i < 100000; i++ {
		parser.Feed(line)
	}
	parser.Finish()
	if samples != 100000 || metadata != 0 || errors != 0 {
		t.Fatalf("counts samples=%d metadata=%d errors=%d", samples, metadata, errors)
	}
}

func TestSpecialNumbersReaderAndWriteAPI(t *testing.T) {
	input := "special_nan NaN\nspecial_pos_inf +Inf\nspecial_neg_inf -Inf\n# EOF\n"
	result := openmetrics.ParseBytes([]byte(input))
	if len(result.Errors) != 0 {
		t.Fatalf("special number errors: %#v", result.Errors)
	}
	if len(result.Samples) != 3 {
		t.Fatalf("special sample count = %d", len(result.Samples))
	}
	if !math.IsNaN(result.Samples[0].Value) {
		t.Fatalf("NaN value = %v", result.Samples[0].Value)
	}
	if !math.IsInf(result.Samples[1].Value, 1) || !math.IsInf(result.Samples[2].Value, -1) {
		t.Fatalf("Inf values = %v, %v", result.Samples[1].Value, result.Samples[2].Value)
	}

	readerResult, err := openmetrics.ParseReader(strings.NewReader(input))
	if err != nil {
		t.Fatalf("ParseReader: %v", err)
	}
	if !reflect.DeepEqual(canonicalize(result), canonicalize(readerResult)) {
		t.Fatalf("ParseReader result mismatch: %#v vs %#v", result, readerResult)
	}

	var handledSamples []openmetrics.Sample
	var handledMetadata int
	parser := openmetrics.NewParser(
		openmetrics.WithSampleHandler(func(sample openmetrics.Sample) { handledSamples = append(handledSamples, sample) }),
		openmetrics.WithMetadataHandler(func(openmetrics.Metadata) { handledMetadata++ }),
	)
	if _, err := parser.Write([]byte("write_metric{ok=\"yes\"} 1\n# EOF\n")); err != nil {
		t.Fatalf("Write: %v", err)
	}
	tail := parser.Finish()
	if len(tail.Samples) != 0 || len(tail.Metadata) != 0 || len(tail.Errors) != 0 {
		t.Fatalf("handler path tail = %#v", tail)
	}
	if len(handledSamples) != 1 || handledMetadata != 1 || !parser.EOFSeen() {
		t.Fatalf("handlers samples=%d metadata=%d eof=%v", len(handledSamples), handledMetadata, parser.EOFSeen())
	}

	parser.Reset()
	if parser.EOFSeen() {
		t.Fatal("Reset did not clear EOF state")
	}
	resetResult := parser.Feed([]byte("after_reset 2\n"))
	parser.Finish()
	if len(resetResult.Samples) != 1 || resetResult.Samples[0].Name != "after_reset" || resetResult.Samples[0].Value != 2 {
		t.Fatalf("reset result = %#v", resetResult)
	}

	samples, errors := openmetrics.Parse([]byte("convenience_metric 3\n"))
	if len(samples) != 1 || samples[0].Name != "convenience_metric" || samples[0].Value != 3 || len(errors) != 0 {
		t.Fatalf("Parse convenience result = %#v errors=%#v", samples, errors)
	}
}

func TestOrdinaryCommentLinesAreIgnored(t *testing.T) {
	result := openmetrics.ParseBytes([]byte("# ordinary human comment\nmetric_after_comment 1\n"))
	if len(result.Errors) != 0 || len(result.Metadata) != 0 || len(result.Samples) != 1 {
		t.Fatalf("ordinary comment result = %#v", result)
	}
}

func TestHelpEscaping(t *testing.T) {
	input := "# HELP escaped_help path C:\\\\data and first\\nsecond\nmetric_help 1\n"
	result := openmetrics.ParseBytes([]byte(input))
	if len(result.Errors) != 0 {
		t.Fatalf("HELP escaping errors: %#v", result.Errors)
	}
	if len(result.Metadata) != 1 {
		t.Fatalf("metadata count = %d", len(result.Metadata))
	}
	wantHelp := "path C:\\data and first\nsecond"
	if result.Metadata[0].Text != wantHelp {
		t.Fatalf("HELP text = %q, want %q", result.Metadata[0].Text, wantHelp)
	}

	badInput := "# HELP bad_help text \\q\nmetric_after_bad_help 1\n"
	badResult := openmetrics.ParseBytes([]byte(badInput))
	if len(badResult.Errors) != 1 || badResult.Errors[0].Kind != openmetrics.ErrorInvalidDirective {
		t.Fatalf("bad HELP result = %#v", badResult.Errors)
	}
	if len(badResult.Samples) != 1 || badResult.Samples[0].Name != "metric_after_bad_help" {
		t.Fatalf("recovery after bad HELP failed: %#v", badResult.Samples)
	}
}

func TestZeroValueParserUsesDefaults(t *testing.T) {
	var parser openmetrics.Parser
	result := parser.Feed([]byte("zero_value_metric 1\n"))
	tail := parser.Finish()
	result.Samples = append(result.Samples, tail.Samples...)
	result.Errors = append(result.Errors, tail.Errors...)
	if len(result.Errors) != 0 || len(result.Samples) != 1 {
		t.Fatalf("zero-value parser result = %#v", result)
	}
	if result.Samples[0].LineNumber != 1 || result.Samples[0].Name != "zero_value_metric" {
		t.Fatalf("unexpected zero-value sample: %#v", result.Samples[0])
	}
}

func lineBounds(t *testing.T, input string, lineNumber int) (int64, int64) {
	t.Helper()
	start := 0
	for current := 1; current < lineNumber; current++ {
		newline := strings.IndexByte(input[start:], '\n')
		if newline < 0 {
			t.Fatalf("line %d not found", current+1)
		}
		start += newline + 1
	}
	newline := strings.IndexByte(input[start:], '\n')
	if newline < 0 {
		t.Fatalf("line %d has no newline", lineNumber)
	}
	return int64(start), int64(start + newline + 1)
}
