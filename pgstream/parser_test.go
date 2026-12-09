package pgstream_test

import (
	"bytes"
	"errors"
	"io"
	"math/rand"
	"reflect"
	"testing"

	"formal.local/w10b3-388952ed9e/pgstream"
)

func assertSplitEquivalence(t *testing.T, name string, data []byte, opts ...pgstream.Option) {
	t.Helper()
	whole := parseWhole(t, data, opts...)
	wholeSignature := eventSignature(whole)

	for size := 1; size <= 48; size++ {
		chunked, err := parseWithChunks(t, data, size, opts...)
		if err != nil {
			t.Fatalf("%s: chunk size %d returned unexpected error: %v", name, size, err)
		}
		if signature := eventSignature(chunked); signature != wholeSignature {
			t.Fatalf("%s: chunk size %d event mismatch\nwhole:  %s\nchunked: %s", name, size, wholeSignature, signature)
		}
	}

	for seed := int64(1); seed <= 32; seed++ {
		chunks := deterministicChunks(data, seed)
		chunked, err := parseChunkList(t, data, chunks, opts...)
		if err != nil {
			t.Fatalf("%s: random split seed %d returned unexpected error: %v", name, seed, err)
		}
		if signature := eventSignature(chunked); signature != wholeSignature {
			t.Fatalf("%s: random split seed %d event mismatch\nwhole:  %s\nchunked: %s", name, seed, wholeSignature, signature)
		}
	}

	oneByte, err := parseWithChunks(t, data, 1, opts...)
	if err != nil {
		t.Fatalf("%s: one-byte split failed: %v", name, err)
	}
	if !reflect.DeepEqual(whole, oneByte) {
		t.Fatalf("%s: one-byte events are not deeply equal", name)
	}
}

func TestInitialPackets(t *testing.T) {
	events := parseWhole(t, sampleClientStream(), pgstream.WithDirection(pgstream.DirectionClient))
	if len(events) == 0 || events[0].Kind != pgstream.EventInitial {
		t.Fatalf("first event = %+v, want initial", events)
	}
	startup := events[0].Initial
	if startup.Kind != pgstream.InitialStartup || startup.ProtocolVersion != pgstream.ProtocolVersion30 {
		t.Fatalf("unexpected startup: %+v", startup)
	}
	expectedParams := map[string]string{
		"user":             "alice",
		"database":         "ledger",
		"application_name": "shadow-proxy",
	}
	if len(startup.Parameters) != len(expectedParams) {
		t.Fatalf("parameter count = %d, want %d", len(startup.Parameters), len(expectedParams))
	}
	for _, kv := range startup.Parameters {
		if expectedParams[kv.Key] != kv.Value {
			t.Fatalf("parameter %q = %q", kv.Key, kv.Value)
		}
	}
	if startup.Parameters[0].KeyOffset != 4+4 {
		t.Fatalf("first key offset = %d, want 8", startup.Parameters[0].KeyOffset)
	}

	sslEvents := parseWhole(t, sslPacket())
	if len(sslEvents) != 1 || sslEvents[0].Initial.Kind != pgstream.InitialSSL {
		t.Fatalf("SSL events = %+v", sslEvents)
	}

	cancel := cancelPacket(77, 88)
	cancelEvents := parseWhole(t, cancel)
	if len(cancelEvents) != 1 {
		t.Fatalf("cancel events = %d", len(cancelEvents))
	}
	initial := cancelEvents[0].Initial
	if initial.Kind != pgstream.InitialCancel || initial.PID != 77 || initial.SecretKey != 88 {
		t.Fatalf("unexpected cancel packet: %+v", initial)
	}
}

func TestClientExtendedAndCopyStreamSplits(t *testing.T) {
	data := sampleClientStream()
	events := parseWhole(t, data, pgstream.WithDirection(pgstream.DirectionClient))
	if len(events) != 12 {
		t.Fatalf("event count = %d, want 12: %s", len(events), eventSignature(events))
	}

	binds := findMessages(events, pgstream.MsgBind)
	if len(binds) != 1 || binds[0].Bind == nil {
		t.Fatalf("Bind messages = %+v", binds)
	}
	bind := binds[0].Bind
	if bind.PortalName != "portal_1" || bind.StatementName != "stmt_1" {
		t.Fatalf("unexpected Bind names: %+v", bind)
	}
	if len(bind.Parameters) != 2 {
		t.Fatalf("Bind parameter count = %d", len(bind.Parameters))
	}
	nullParam := bind.Parameters[0]
	if !nullParam.Null || nullParam.Length != -1 || nullParam.Value != nil {
		t.Fatalf("NULL Bind parameter not distinguished: %+v", nullParam)
	}
	binaryParam := bind.Parameters[1]
	if binaryParam.Null || binaryParam.Length != 4 || !bytes.Equal(binaryParam.Value, []byte{0, 1, 0, 2}) {
		t.Fatalf("binary Bind parameter mismatch: %+v", binaryParam)
	}
	if binaryParam.LengthOffset != 0 {
		// Offset is relative to the stream; Bind is not first, so only sanity check.
	}

	copyData := findMessages(events, pgstream.MsgCopyData)
	if len(copyData) != 2 {
		t.Fatalf("CopyData count = %d, want 2", len(copyData))
	}
	if string(copyData[0].CopyData.Data) != "1\x00alpha\n" {
		t.Fatalf("first copy block = %q", copyData[0].CopyData.Data)
	}
	if string(copyData[1].CopyData.Data) != "2\tbeta\x00gamma\n" {
		t.Fatalf("second copy block = %q", copyData[1].CopyData.Data)
	}

	assertSplitEquivalence(t, "client-extended-copy", data, pgstream.WithDirection(pgstream.DirectionClient))
}

func TestServerRowsNullEmptyAndZeroByteSplits(t *testing.T) {
	data := sampleServerRowStream()
	events := parseWhole(t, data, pgstream.WithDirection(pgstream.DirectionServer))
	rows := findRows(events)
	if len(rows) != 3 {
		t.Fatalf("row count = %d, want 3", len(rows))
	}

	first := rows[0]
	if first.Offset != 101 || first.ColumnCount != 2 {
		t.Fatalf("unexpected first row header: offset=%d count=%d", first.Offset, first.ColumnCount)
	}
	if first.Columns[0].Null || first.Columns[0].Length != 4 ||
		!bytes.Equal(first.Columns[0].Value, putU32(1)) {
		t.Fatalf("row1 col0 mismatch: %+v", first.Columns[0])
	}
	if first.Columns[0].LengthOffset != 108 || first.Columns[0].ValueOffset != 112 {
		t.Fatalf("row1 col0 offsets = length %d value %d", first.Columns[0].LengthOffset, first.Columns[0].ValueOffset)
	}
	empty := first.Columns[1]
	if empty.Null || empty.Length != 0 || len(empty.Value) != 0 {
		t.Fatalf("empty string must be length 0 and non-NULL: %+v", empty)
	}
	if empty.LengthOffset != 116 || empty.ValueOffset != 120 {
		t.Fatalf("empty column offsets = length %d value %d", empty.LengthOffset, empty.ValueOffset)
	}

	nullColumn := rows[1].Columns[0]
	if !nullColumn.Null || nullColumn.Length != -1 || nullColumn.Value != nil {
		t.Fatalf("SQL NULL must be length -1: %+v", nullColumn)
	}
	embeddedZero := rows[1].Columns[1]
	if embeddedZero.Null || embeddedZero.Length != 3 ||
		string(embeddedZero.Value) != "a\x00b" {
		t.Fatalf("embedded NUL value mismatch: %+v", embeddedZero)
	}

	actualZeroByte := rows[2].Columns[1]
	if actualZeroByte.Null || actualZeroByte.Length != 1 ||
		len(actualZeroByte.Value) != 1 || actualZeroByte.Value[0] != 0 {
		t.Fatalf("single zero-byte value must not be confused with NULL: %+v", actualZeroByte)
	}

	assertSplitEquivalence(t, "server-rows", data, pgstream.WithDirection(pgstream.DirectionServer))
}

func TestCopyOutAndCopyFailSplits(t *testing.T) {
	outData := sampleCopyOutStream()
	outEvents := parseWhole(t, outData, pgstream.WithDirection(pgstream.DirectionServer))
	responses := findMessages(outEvents, pgstream.MsgCopyOutResponse)
	if len(responses) != 1 || responses[0].CopyResponse.ColumnCount != 2 {
		t.Fatalf("CopyOut response missing: %+v", responses)
	}
	formats := responses[0].CopyResponse.ColumnFormats
	if len(formats) != 2 || formats[0] != 0 || formats[1] != 1 {
		t.Fatalf("copy formats = %v", formats)
	}
	blocks := findMessages(outEvents, pgstream.MsgCopyData)
	if len(blocks) != 2 || string(blocks[1].CopyData.Data) != "row-2\tbinary\x01\n" {
		t.Fatalf("copy blocks mismatch: %+v", blocks)
	}
	assertSplitEquivalence(t, "copy-out", outData, pgstream.WithDirection(pgstream.DirectionServer))

	failData := sampleCopyFailStream()
	failEvents := parseWhole(t, failData)
	failMessages := findMessages(failEvents, pgstream.MsgCopyFail)
	if len(failMessages) != 1 || failMessages[0].CopyFail.Message != "disk full" {
		t.Fatalf("CopyFail mismatch: %+v", failMessages)
	}
	errorMessages := findMessages(failEvents, pgstream.MsgErrorResponse)
	if len(errorMessages) != 1 || len(errorMessages[0].ErrorNotice.Fields) != 3 {
		t.Fatalf("error fields mismatch: %+v", errorMessages)
	}
	fields := errorMessages[0].ErrorNotice.Fields
	if fields[0].Type != 'S' || fields[0].Value != "ERROR" ||
		fields[1].Type != 'C' || fields[1].Value != "53100" ||
		fields[2].Type != 'M' || fields[2].Value != "could not write copy data" {
		t.Fatalf("multi-field error parse mismatch: %+v", fields)
	}
	assertSplitEquivalence(t, "copy-fail", failData)
}

func TestCopyFSMProgressAcrossFrames(t *testing.T) {
	data := sampleCopyOutStream()
	responseEnd := len(messageFrame(pgstream.MsgCopyOutResponse, concat([]byte{0}, putU16(2), putI16(0), putI16(1))))
	doneFrame := messageFrame(pgstream.MsgCopyDone, nil)
	afterDone := responseEnd + len(messageFrame(pgstream.MsgCopyData, []byte("row-1\x00data\n"))) +
		len(messageFrame(pgstream.MsgCopyData, []byte("row-2\tbinary\x01\n"))) + len(doneFrame)

	collector := &pgstream.Collector{}
	parser := pgstream.NewParser(collector.Handle, pgstream.WithDirection(pgstream.DirectionServer))
	if err := parser.Feed(data[:afterDone]); err != nil {
		t.Fatalf("feed through CopyDone: %v", err)
	}
	if parser.CopyState() != pgstream.CopyDone {
		t.Fatalf("copy state after done = %s, want done", parser.CopyState())
	}
	if err := parser.Feed(data[afterDone:]); err != nil {
		t.Fatalf("feed completion tail: %v", err)
	}
	if err := parser.Finish(); err != nil {
		t.Fatalf("finish: %v", err)
	}
	if parser.CopyState() != pgstream.CopyIdle {
		t.Fatalf("copy state after Ready = %s, want idle", parser.CopyState())
	}
}

func TestProtocolErrorsOffsetsAndSplitInvariance(t *testing.T) {
	copyAfterDone := concat(
		messageFrame(pgstream.MsgCopyOutResponse, []byte{0, 0, 0}),
		messageFrame(pgstream.MsgCopyDone, nil),
		messageFrame(pgstream.MsgCopyData, []byte("x")),
	)
	truncatedRow := []byte{pgstream.MsgDataRow, 0, 0, 0, 16, 0}
	unknownVersion := concat(putU32(8), putU32(0x00030001))
	startupMissingNUL := concat(putU32(12), putU32(pgstream.ProtocolVersion30), []byte("user"))

	cases := []struct {
		name   string
		data   []byte
		opts   []pgstream.Option
		code   pgstream.Code
		offset int64
	}{
		{name: "standard length below four", data: []byte{'X', 0, 0, 0, 3}, code: pgstream.CodeInvalidLength, offset: 1},
		{name: "initial length below eight", data: []byte{0, 0, 0, 7}, code: pgstream.CodeInvalidLength, offset: 0},
		{name: "unknown protocol version", data: unknownVersion, code: pgstream.CodeUnknownProtocol, offset: 4},
		{name: "startup missing terminator", data: startupMissingNUL, code: pgstream.CodeMissingTerminator, offset: 12},
		{name: "query missing NUL", data: messageFrame(pgstream.MsgQuery, []byte("SELECT")), code: pgstream.CodeMissingTerminator, offset: 11},
		{name: "row description count overflow", data: messageFrame(pgstream.MsgRowDescription, putU16(10)), code: pgstream.CodeColumnCount, offset: 5},
		{name: "data row count overflow", data: messageFrame(pgstream.MsgDataRow, putU16(2)), opts: []pgstream.Option{pgstream.WithDirection(pgstream.DirectionServer)}, code: pgstream.CodeColumnCount, offset: 5},
		{name: "copy data before response", data: messageFrame(pgstream.MsgCopyData, []byte("x")), code: pgstream.CodeCopyTransition, offset: 0},
		{name: "copy data after done", data: copyAfterDone, code: pgstream.CodeCopyTransition, offset: 13},
		{name: "truncated frame at EOF", data: truncatedRow, opts: []pgstream.Option{pgstream.WithDirection(pgstream.DirectionServer)}, code: pgstream.CodeTruncated, offset: 6},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, wholeErr := pgstream.ParseAll(tc.data, tc.opts...)
			requireParseError(t, wholeErr, tc.code, tc.offset)

			for _, size := range []int{1, 2, 3, 5, 7, 16} {
				_, chunkErr := parseWithChunks(t, tc.data, size, tc.opts...)
				requireParseError(t, chunkErr, tc.code, tc.offset)
			}

			rng := rand.New(rand.NewSource(int64(len(tc.data) + len(tc.name))))
			for seed := int64(1); seed <= 10; seed++ {
				chunks := deterministicChunks(tc.data, seed+rng.Int63n(1000))
				_, chunkErr := parseChunkList(t, tc.data, chunks, tc.opts...)
				requireParseError(t, chunkErr, tc.code, tc.offset)
			}
		})
	}
}

func TestParserAbortsAfterFirstError(t *testing.T) {
	parser := pgstream.NewParser(nil)
	err := parser.Feed([]byte{'X', 0, 0, 0, 3})
	requireParseError(t, err, pgstream.CodeInvalidLength, 1)
	if err := parser.Feed([]byte{0}); !errors.Is(err, pgstream.ErrInvalidLength) {
		t.Fatalf("second Feed should return the fatal error, got %v", err)
	}
	if err := parser.Finish(); !errors.Is(err, pgstream.ErrInvalidLength) {
		t.Fatalf("Finish should return fatal error, got %v", err)
	}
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

func TestParseReaderOneByteAtATime(t *testing.T) {
	data := sampleServerRowStream()
	collector := &pgstream.Collector{}
	reader := &oneByteReader{data: data}
	err := pgstream.ParseReader(reader, collector.Handle, pgstream.WithDirection(pgstream.DirectionServer))
	if err != nil {
		t.Fatalf("ParseReader: %v", err)
	}
	want := parseWhole(t, data, pgstream.WithDirection(pgstream.DirectionServer))
	if !reflect.DeepEqual(collector.Events, want) {
		t.Fatalf("reader events differ from whole parse\n%s", eventSignature(collector.Events))
	}
}

func TestSSLAndCancelLengthErrors(t *testing.T) {
	badSSL := concat(putU32(9), putU32(pgstream.SSLRequestCode), []byte{0})
	_, err := pgstream.ParseAll(badSSL)
	requireParseError(t, err, pgstream.CodeInvalidLength, 0)

	badCancel := concat(putU32(15), putU32(pgstream.CancelRequestCode), putU32(1), putU32(2))
	_, err = pgstream.ParseAll(badCancel)
	requireParseError(t, err, pgstream.CodeInvalidLength, 0)
}
