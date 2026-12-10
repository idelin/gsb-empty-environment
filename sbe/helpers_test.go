package sbe_test

import (
	"bytes"
	"encoding/binary"
	"io"
	"math"
	"testing"

	"formal.local/w10b3-2a083e87ec/sbe"
)

const testSchemaID uint16 = 42
const testTemplateID uint16 = 1001

type fixture struct {
	schema *sbe.Schema
	v1     []byte
	v2     []byte
	stream []byte
}

type chunkReader struct {
	data []byte
	pos  int
	size int
}

func (r *chunkReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.data) {
		return 0, io.EOF
	}
	limit := r.size
	if limit <= 0 || limit > len(p) {
		limit = len(p)
	}
	remaining := len(r.data) - r.pos
	if limit > remaining {
		limit = remaining
	}
	n := copy(p, r.data[r.pos:r.pos+limit])
	r.pos += n
	return n, nil
}

func newTestSchema(tb testing.TB) *sbe.Schema {
	tb.Helper()

	quoteType := &sbe.Type{
		Name: "Quote",
		Kind: sbe.KindComposite,
		Members: []sbe.Field{
			{ID: 10, Name: "bid", Type: &sbe.Type{Name: "int64", Kind: sbe.KindInt64}},
			{ID: 11, Name: "ask", Type: &sbe.Type{Name: "int64", Kind: sbe.KindInt64}},
			{ID: 12, Name: "level", Type: &sbe.Type{Name: "uint8", Kind: sbe.KindUint8}},
		},
	}
	flagsType := &sbe.Type{
		Name:     "MDEntryFlags",
		Kind:     sbe.KindSet,
		Encoding: sbe.KindUint8,
		Choices: []sbe.Choice{
			{Name: "Bid", Bit: 0},
			{Name: "Ask", Bit: 1},
			{Name: "Aggressor", Bit: 2},
		},
	}
	statusType := &sbe.Type{
		Name:     "OrderStatus",
		Kind:     sbe.KindEnum,
		Encoding: sbe.KindUint8,
		EnumValues: []sbe.EnumValue{
			{Name: "Good", Value: 1},
			{Name: "Bad", Value: 2},
		},
	}
	tagsType := &sbe.Type{
		Name:     "EntryTags",
		Kind:     sbe.KindSet,
		Encoding: sbe.KindUint16,
		Choices: []sbe.Choice{
			{Name: "Bid", Bit: 0},
			{Name: "Ask", Bit: 1},
			{Name: "Aggressor", Bit: 2},
		},
	}

	fills := &sbe.Group{
		ID:   500,
		Name: "Fills",
		Fields: []sbe.Field{
			{ID: 501, Name: "fillID", Type: &sbe.Type{Name: "uint64", Kind: sbe.KindUint64}},
			{ID: 502, Name: "fillPrice", Type: &sbe.Type{Name: "int64", Kind: sbe.KindInt64}},
		},
	}
	legs := &sbe.Group{
		ID:   300,
		Name: "Legs",
		Fields: []sbe.Field{
			{ID: 301, Name: "legID", Type: &sbe.Type{Name: "uint16", Kind: sbe.KindUint16}},
			{ID: 302, Name: "ratio", Type: &sbe.Type{Name: "int32", Kind: sbe.KindInt32}},
		},
		Groups: []*sbe.Group{fills},
		Data: []sbe.VarField{
			{ID: 303, Name: "fillNote", LengthKind: sbe.KindUint32},
		},
	}
	entries := &sbe.Group{
		ID:   200,
		Name: "Entries",
		Fields: []sbe.Field{
			{ID: 201, Name: "entryType", Type: &sbe.Type{Name: "uint8", Kind: sbe.KindUint8}},
			{ID: 202, Name: "price", Type: &sbe.Type{Name: "int64", Kind: sbe.KindInt64}},
			{ID: 203, Name: "size", Type: &sbe.Type{Name: "uint32", Kind: sbe.KindUint32}},
			{ID: 204, Name: "active", Type: &sbe.Type{Name: "boolean", Kind: sbe.KindBool}},
			{ID: 205, Name: "maybeQty", Type: &sbe.Type{Name: "uint32", Kind: sbe.KindUint32}, Nullable: true},
			{ID: 206, Name: "tags", Type: tagsType},
		},
		Groups: []*sbe.Group{legs},
		Data: []sbe.VarField{
			{ID: 207, Name: "symbol", LengthKind: sbe.KindUint32},
		},
	}
	message := &sbe.Message{
		ID:   testTemplateID,
		Name: "MarketSnapshot",
		Fields: []sbe.Field{
			{ID: 1, Name: "seq", Type: &sbe.Type{Name: "uint64", Kind: sbe.KindUint64}},
			{ID: 2, Name: "price", Type: &sbe.Type{Name: "int64", Kind: sbe.KindInt64}},
			{ID: 3, Name: "quantity", Type: &sbe.Type{Name: "uint32", Kind: sbe.KindUint32}},
			{ID: 4, Name: "flags", Type: flagsType},
			{ID: 5, Name: "status", Type: statusType},
			{ID: 6, Name: "maybeRate", Type: &sbe.Type{Name: "int32", Kind: sbe.KindInt32}, Nullable: true},
			{ID: 7, Name: "quote", Type: quoteType},
			{ID: 8, Name: "venue", Type: &sbe.Type{Name: "venueBytes", Kind: sbe.KindBytes, Length: 4}},
		},
		Groups: []*sbe.Group{entries},
		Data: []sbe.VarField{
			{ID: 900, Name: "marketNote", LengthKind: sbe.KindUint32},
		},
	}
	schema := sbe.NewSchema(testSchemaID, "MarketLake", 1)
	if err := schema.AddMessage(message); err != nil {
		tb.Fatalf("compile schema: %v", err)
	}
	return schema
}

func putU8(buffer *bytes.Buffer, value uint8) { buffer.WriteByte(value) }

func putU16(buffer *bytes.Buffer, value uint16) {
	var raw [2]byte
	binary.LittleEndian.PutUint16(raw[:], value)
	buffer.Write(raw[:])
}

func putU32(buffer *bytes.Buffer, value uint32) {
	var raw [4]byte
	binary.LittleEndian.PutUint32(raw[:], value)
	buffer.Write(raw[:])
}

func putU64(buffer *bytes.Buffer, value uint64) {
	var raw [8]byte
	binary.LittleEndian.PutUint64(raw[:], value)
	buffer.Write(raw[:])
}

func putI32(buffer *bytes.Buffer, value int32) { putU32(buffer, uint32(value)) }
func putI64(buffer *bytes.Buffer, value int64) { putU64(buffer, uint64(value)) }

func putFrame(buffer *bytes.Buffer, blockLength uint16, templateID, schemaID, version uint16) {
	putU16(buffer, blockLength)
	putU16(buffer, templateID)
	putU16(buffer, schemaID)
	putU16(buffer, version)
}

func putVarBytes(buffer *bytes.Buffer, value []byte) {
	putU32(buffer, uint32(len(value)))
	buffer.Write(value)
}

func appendFillGroup(buffer *bytes.Buffer, entryIndex int) {
	putU16(buffer, 16) // Fills base block length
	putU16(buffer, 1)  // one fill
	putU64(buffer, uint64(9001+entryIndex))
	putI64(buffer, int64(50+entryIndex))
}

func appendLegsGroup(buffer *bytes.Buffer, entryIndex int) {
	putU16(buffer, 6) // Legs base block length
	putU16(buffer, 1)
	putU16(buffer, uint16(11+entryIndex))
	putI32(buffer, -3)
	appendFillGroup(buffer, entryIndex)
	putVarBytes(buffer, []byte("leg-note"))
}

func appendEntryBody(buffer *bytes.Buffer, entryIndex int, extension []byte) {
	putU8(buffer, uint8(1+entryIndex))
	putI64(buffer, int64(99999-entryIndex*10))
	putU32(buffer, uint32(100+entryIndex))
	if entryIndex == 0 {
		putU8(buffer, 1)               // active
		putU32(buffer, math.MaxUint32) // maybeQty null
	} else {
		putU8(buffer, 0)
		putU32(buffer, uint32(42+entryIndex))
	}
	putU16(buffer, 0b00000110) // Ask | Aggressor
	buffer.Write(extension)
	appendLegsGroup(buffer, entryIndex)
	putVarBytes(buffer, []byte("AAPL"))
}

func appendEntriesGroup(buffer *bytes.Buffer, count int, extension []byte) {
	putU16(buffer, uint16(20+len(extension)))
	putU16(buffer, uint16(count))
	for index := 0; index < count; index++ {
		appendEntryBody(buffer, index, extension)
	}
}

func encodeMessage(version uint16, rootExtension []byte, entryCount int, entryExtension []byte, marketNote string) []byte {
	var root bytes.Buffer
	putU64(&root, uint64(1000+version))
	putI64(&root, -1234567)
	putU32(&root, 1000)
	putU8(&root, 0b00000101) // Bid | Aggressor
	putU8(&root, 2)          // Status.Bad
	putI32(&root, math.MinInt32)
	putI64(&root, 101) // quote.bid
	putI64(&root, 102) // quote.ask
	putU8(&root, 7)    // quote.level
	root.WriteString("NYSE")
	root.Write(rootExtension)

	var message bytes.Buffer
	putFrame(&message, uint16(47+len(rootExtension)), testTemplateID, testSchemaID, version)
	message.Write(root.Bytes())
	appendEntriesGroup(&message, entryCount, entryExtension)
	putVarBytes(&message, []byte(marketNote))
	return message.Bytes()
}

func newFixture(tb testing.TB) *fixture {
	tb.Helper()
	schema := newTestSchema(tb)
	first := encodeMessage(1, nil, 2, nil, "market-v1")
	second := encodeMessage(2, []byte{0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}, 1, []byte{1, 2, 3, 4}, "market-v2-new")
	stream := make([]byte, 0, len(first)+len(second))
	stream = append(stream, first...)
	stream = append(stream, second...)
	return &fixture{schema: schema, v1: first, v2: second, stream: stream}
}

func recordDecode(t *testing.T, data []byte, chunkSize int, schema *sbe.Schema, options ...sbe.Option) []RecordedEvent {
	t.Helper()
	var reader io.Reader = bytes.NewReader(data)
	if chunkSize > 0 {
		reader = &chunkReader{data: data, size: chunkSize}
	}
	recorder := &recordingHandler{}
	allOptions := make([]sbe.Option, 0, len(options)+1)
	allOptions = append(allOptions, options...)
	allOptions = append(allOptions, sbe.WithPaths(true))
	if err := sbe.Decode(reader, schema, recorder, allOptions...); err != nil {
		t.Fatalf("Decode chunkSize=%d: %v", chunkSize, err)
	}
	return recorder.events
}

func recordStreamChunks(t *testing.T, data []byte, schema *sbe.Schema, sizes func() int) []RecordedEvent {
	t.Helper()
	recorder := &recordingHandler{}
	parser, err := sbe.NewStream(schema, recorder, sbe.WithPaths(true))
	if err != nil {
		t.Fatalf("NewStream: %v", err)
	}
	for pos := 0; pos < len(data); {
		size := sizes()
		if size <= 0 {
			size = 1
		}
		if size > len(data)-pos {
			size = len(data) - pos
		}
		if _, err := parser.Feed(data[pos : pos+size]); err != nil {
			t.Fatalf("Feed at %d size %d: %v", pos, size, err)
		}
		pos += size
	}
	if err := parser.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	return recorder.events
}

func findField(events []RecordedEvent, path string) (sbe.FieldEvent, bool) {
	for _, event := range events {
		if event.Kind == sbe.EventField && event.Field.Path == path {
			return event.Field, true
		}
	}
	return sbe.FieldEvent{}, false
}

func findVar(events []RecordedEvent, path string) (sbe.VarEvent, bool) {
	for _, event := range events {
		if event.Kind == sbe.EventVarData && event.Var.Path == path {
			return event.Var, true
		}
	}
	return sbe.VarEvent{}, false
}
