package sbe_test

import (
	"bytes"
	"fmt"
	"math"
	"reflect"
	"testing"

	"formal.local/w10b3-2a083e87ec/sbe"
)

func TestChunkedDecodeMatchesOneShot(t *testing.T) {
	fixture := newFixture(t)
	want := recordDecode(t, fixture.stream, 0, fixture.schema)

	for chunkSize := 1; chunkSize <= 80; chunkSize++ {
		got := recordDecode(t, fixture.stream, chunkSize, fixture.schema)
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("chunk size %d produced %d events, one-shot %d; first difference: %s",
				chunkSize, len(got), len(want), firstEventDifference(got, want))
		}
	}

	for _, chunkSize := range []int{97, 128, 257, 4096} {
		got := recordDecode(t, fixture.stream, chunkSize, fixture.schema)
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("chunk size %d mismatch: %s", chunkSize, firstEventDifference(got, want))
		}
	}
}

func TestStreamParserRandomChunksMatchesOneShot(t *testing.T) {
	fixture := newFixture(t)
	want := recordDecode(t, fixture.stream, 0, fixture.schema)

	seed := int64(20261210)
	for trial := 0; trial < 24; trial++ {
		rng := newDeterministicRNG(seed + int64(trial))
		got := recordStreamChunks(t, fixture.stream, fixture.schema, func() int {
			return 1 + rng.Intn(129)
		})
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("random trial %d mismatch: %s", trial, firstEventDifference(got, want))
		}
	}

	oneByte := recordStreamChunks(t, fixture.stream, fixture.schema, func() int { return 1 })
	if !reflect.DeepEqual(oneByte, want) {
		t.Fatalf("one-byte Feed mismatch: %s", firstEventDifference(oneByte, want))
	}
}

func TestRichEventValuesOffsetsAndNulls(t *testing.T) {
	fixture := newFixture(t)
	events := recordDecode(t, fixture.stream, 0, fixture.schema)

	if len(events) != 100 {
		t.Fatalf("expected 100 events, got %d", len(events))
	}
	if len(fixture.v1) != 212 {
		t.Fatalf("first fixture length = %d, expected 212", len(fixture.v1))
	}
	if len(fixture.v2) != 156 {
		t.Fatalf("second fixture length = %d, expected 156", len(fixture.v2))
	}
	if len(fixture.stream) != 368 {
		t.Fatalf("stream length = %d, expected 368", len(fixture.stream))
	}

	messages := make([]RecordedEvent, 0, 2)
	for _, event := range events {
		if event.Kind == sbe.EventMessage {
			messages = append(messages, event)
		}
	}
	if len(messages) != 2 {
		t.Fatalf("expected 2 message events, got %d", len(messages))
	}
	if messages[0].Offset != 0 || messages[0].Frame.Version != 1 || messages[0].Frame.BlockLength != 47 {
		t.Fatalf("unexpected first frame: %#v", messages[0].Frame)
	}
	if messages[1].Offset != int64(len(fixture.v1)) || messages[1].Frame.Version != 2 || messages[1].Frame.BlockLength != 53 {
		t.Fatalf("unexpected second frame offset/frame: offset=%d frame=%#v", messages[1].Offset, messages[1].Frame)
	}

	seq, ok := findField(events, "MarketSnapshot.seq")
	if !ok || seq.U64 != 1001 || seq.Offset != 8 {
		t.Fatalf("unexpected seq event: %#v ok=%v", seq, ok)
	}
	rate, ok := findField(events, "MarketSnapshot.maybeRate")
	if !ok || !rate.Null || rate.U64 != uint64(1<<31) || rate.Int64() != math.MinInt32 || rate.Offset != 30 {
		t.Fatalf("unexpected null rate event: %#v", rate)
	}
	flags, ok := findField(events, "MarketSnapshot.flags")
	if !ok || flags.U64 != 5 || !reflect.DeepEqual(flags.Bits, []string{"Bid", "Aggressor"}) {
		t.Fatalf("unexpected flags event: %#v", flags)
	}
	status, ok := findField(events, "MarketSnapshot.status")
	if !ok || status.Enum != "Bad" || status.U64 != 2 {
		t.Fatalf("unexpected status event: %#v", status)
	}
	bid, ok := findField(events, "MarketSnapshot.quote.bid")
	if !ok || bid.Int64() != 101 || bid.Offset != 34 {
		t.Fatalf("unexpected composite bid: %#v", bid)
	}
	level, ok := findField(events, "MarketSnapshot.quote.level")
	if !ok || level.U64 != 7 || level.Offset != 50 {
		t.Fatalf("unexpected composite level: %#v", level)
	}
	venue, ok := findField(events, "MarketSnapshot.venue")
	if !ok || string(venue.Bytes) != "NYSE" || venue.Offset != 51 {
		t.Fatalf("unexpected venue bytes: %#v", venue)
	}

	maybeQty, ok := findField(events, "MarketSnapshot.Entries[0].maybeQty")
	if !ok || !maybeQty.Null || maybeQty.U64 != math.MaxUint32 || maybeQty.Offset != 73 {
		t.Fatalf("unexpected group null event: %#v", maybeQty)
	}
	tags, ok := findField(events, "MarketSnapshot.Entries[0].tags")
	if !ok || tags.U64 != 6 || !reflect.DeepEqual(tags.Bits, []string{"Ask", "Aggressor"}) {
		t.Fatalf("unexpected tags event: %#v", tags)
	}
	fillID, ok := findField(events, "MarketSnapshot.Entries[0].Legs[0].Fills[0].fillID")
	if !ok || fillID.U64 != 9001 || fillID.Offset != 93 {
		t.Fatalf("unexpected nested fill id: %#v", fillID)
	}

	legNote, ok := findVar(events, "MarketSnapshot.Entries[0].Legs[0].fillNote")
	if !ok || string(legNote.Data) != "leg-note" || legNote.LengthOffset != 109 || legNote.DataOffset != 113 {
		t.Fatalf("unexpected leg variable event: %#v", legNote)
	}
	symbol, ok := findVar(events, "MarketSnapshot.Entries[0].symbol")
	if !ok || string(symbol.Data) != "AAPL" || symbol.LengthOffset != 121 || symbol.DataOffset != 125 {
		t.Fatalf("unexpected symbol event: %#v", symbol)
	}
	marketNote, ok := findVar(events, "MarketSnapshot.marketNote")
	if !ok || string(marketNote.Data) != "market-v1" || marketNote.LengthOffset != 199 {
		t.Fatalf("unexpected root variable event: %#v", marketNote)
	}

	var rootSkip, entrySkip *RecordedEvent
	for i := range events {
		event := &events[i]
		if event.Kind == sbe.EventExtension && event.Skip.Scope == "root" && event.Offset == 267 {
			rootSkip = event
		}
		if event.Kind == sbe.EventExtension && event.Skip.Scope == "group-entry" && event.Offset == 297 {
			entrySkip = event
		}
	}
	if rootSkip == nil || rootSkip.Skip.Length != 6 || rootSkip.Skip.BaseLength != 47 || rootSkip.Skip.ActualLength != 53 {
		t.Fatalf("missing or invalid root extension event: %#v", rootSkip)
	}
	if entrySkip == nil || entrySkip.Skip.Length != 4 || entrySkip.Skip.BaseLength != 20 || entrySkip.Skip.ActualLength != 24 {
		t.Fatalf("missing or invalid group extension event: %#v", entrySkip)
	}
}

func TestTruncationReportsFirstMissingOffset(t *testing.T) {
	fixture := newFixture(t)
	for _, message := range [][]byte{fixture.v1, fixture.v2} {
		for truncated := 1; truncated < len(message); truncated++ {
			recorder := &recordingHandler{}
			err := sbe.Decode(bytes.NewReader(message[:truncated]), fixture.schema, recorder)
			if err == nil {
				t.Fatalf("truncated at %d: expected error", truncated)
			}
			parseErr, ok := sbe.AsParseError(err)
			if !ok {
				t.Fatalf("truncated at %d: expected *ParseError, got %T %v", truncated, err, err)
			}
			if parseErr.Category != sbe.ErrTruncated {
				t.Fatalf("truncated at %d: category=%s error=%v", truncated, parseErr.Category, err)
			}
			if parseErr.Offset != int64(truncated) {
				t.Fatalf("truncated at %d: reported offset %d", truncated, parseErr.Offset)
			}
		}
	}
}

func TestProtocolViolationOffsetsAndCategories(t *testing.T) {
	fixture := newFixture(t)
	noop := sbe.BaseHandler{}

	var unknownTemplate bytes.Buffer
	putFrame(&unknownTemplate, 47, 9999, testSchemaID, 1)
	assertParseError(t, sbe.Decode(bytes.NewReader(unknownTemplate.Bytes()), fixture.schema, noop),
		sbe.ErrUnknownTemplate, 2)

	var unknownSchema bytes.Buffer
	putFrame(&unknownSchema, 47, testTemplateID, 9999, 1)
	assertParseError(t, sbe.Decode(bytes.NewReader(unknownSchema.Bytes()), fixture.schema, noop),
		sbe.ErrUnknownSchema, 4)

	var rootTooSmall bytes.Buffer
	putFrame(&rootTooSmall, 10, testTemplateID, testSchemaID, 1)
	rootTooSmall.Write(make([]byte, 10))
	assertParseError(t, sbe.Decode(bytes.NewReader(rootTooSmall.Bytes()), fixture.schema, noop),
		sbe.ErrBlockTooSmall, 0)

	var groupTooSmall bytes.Buffer
	putFrame(&groupTooSmall, 47, testTemplateID, testSchemaID, 1)
	groupTooSmall.Write(make([]byte, 47))
	putU16(&groupTooSmall, 1)
	putU16(&groupTooSmall, 0)
	assertParseError(t, sbe.Decode(bytes.NewReader(groupTooSmall.Bytes()), fixture.schema, noop),
		sbe.ErrBlockTooSmall, 55)

	var countOutOfRange bytes.Buffer
	putFrame(&countOutOfRange, 47, testTemplateID, testSchemaID, 1)
	countOutOfRange.Write(make([]byte, 47))
	putU16(&countOutOfRange, 20)
	putU16(&countOutOfRange, 3)
	assertParseError(t,
		sbe.Decode(bytes.NewReader(countOutOfRange.Bytes()), fixture.schema, noop, sbe.WithMaxGroupCount(2)),
		sbe.ErrGroupCountOutOfRange, 57)

	var tooDeep bytes.Buffer
	putFrame(&tooDeep, 47, testTemplateID, testSchemaID, 1)
	tooDeep.Write(make([]byte, 47))
	putU16(&tooDeep, 20) // Entries block
	putU16(&tooDeep, 1)  // one entry
	tooDeep.Write(make([]byte, 20))
	putU16(&tooDeep, 6) // Legs header starts at offset 79
	putU16(&tooDeep, 1)
	assertParseError(t,
		sbe.Decode(bytes.NewReader(tooDeep.Bytes()), fixture.schema, noop, sbe.WithMaxDepth(1)),
		sbe.ErrDepthLimit, 79)
}

func TestEmptyStreamIsValid(t *testing.T) {
	fixture := newFixture(t)
	recorder := &recordingHandler{}
	if err := sbe.Decode(bytes.NewReader(nil), fixture.schema, recorder); err != nil {
		t.Fatalf("empty stream: %v", err)
	}
	if len(recorder.events) != 0 {
		t.Fatalf("empty stream produced %d events", len(recorder.events))
	}

	streamRecorder := &recordingHandler{}
	parser, err := sbe.NewStream(fixture.schema, streamRecorder)
	if err != nil {
		t.Fatal(err)
	}
	if err := parser.Close(); err != nil {
		t.Fatalf("empty push stream: %v", err)
	}
	if len(streamRecorder.events) != 0 {
		t.Fatalf("empty push stream produced %d events", len(streamRecorder.events))
	}
}

func assertParseError(t *testing.T, err error, category sbe.Category, offset int64) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected %s at %d, got nil", category, offset)
	}
	parseErr, ok := sbe.AsParseError(err)
	if !ok {
		t.Fatalf("expected *ParseError, got %T: %v", err, err)
	}
	if parseErr.Category != category {
		t.Fatalf("expected category %s, got %s (%v)", category, parseErr.Category, err)
	}
	if parseErr.Offset != offset {
		t.Fatalf("expected offset %d, got %d: %v", offset, parseErr.Offset, err)
	}
}

func firstEventDifference(got, want []RecordedEvent) string {
	limit := len(got)
	if len(want) < limit {
		limit = len(want)
	}
	for i := 0; i < limit; i++ {
		if !reflect.DeepEqual(got[i], want[i]) {
			return fmt.Sprintf("event %d\n  got:  %#v\n  want: %#v", i, got[i], want[i])
		}
	}
	return "length differs"
}
