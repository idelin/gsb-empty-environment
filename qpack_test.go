package qpack

import (
	"bytes"
	"encoding/hex"
	"errors"
	"testing"
)

func mustCapacity(t *testing.T, encoder *Encoder, capacity uint64) []byte {
	t.Helper()
	instruction, err := encoder.SetDynamicTableCapacity(capacity)
	if err != nil {
		t.Fatalf("SetDynamicTableCapacity: %v", err)
	}
	return instruction
}

func mustInsert(t *testing.T, encoder *Encoder, name, value string) []byte {
	t.Helper()
	instruction, err := encoder.Insert(name, value)
	if err != nil {
		t.Fatalf("Insert: %v", err)
	}
	return instruction
}

func mustEncodeSection(t *testing.T, encoder *Encoder, streamID uint64, fields []HeaderField) []byte {
	t.Helper()
	block, err := encoder.EncodeFieldSection(streamID, fields)
	if err != nil {
		t.Fatalf("EncodeFieldSection: %v", err)
	}
	return block
}

func assertFields(t *testing.T, got, want []HeaderField) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("field count = %d, want %d", len(got), len(want))
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("field %d = %#v, want %#v", i, got[i], want[i])
		}
	}
}

func TestStaticTable(t *testing.T) {
	if len(StaticTable) != 99 {
		t.Fatalf("static table length = %d", len(StaticTable))
	}
	tests := []struct {
		index uint64
		name  string
		value string
	}{
		{0, ":authority", ""},
		{17, ":method", "GET"},
		{23, ":scheme", "https"},
		{31, "accept-encoding", "gzip, deflate, br"},
		{64, ":status", "204"},
		{98, "x-frame-options", "sameorigin"},
	}
	for _, test := range tests {
		entry, ok := StaticEntry(test.index)
		if !ok || entry.Name != test.name || entry.Value != test.value {
			t.Fatalf("static[%d] = %#v, %v", test.index, entry, ok)
		}
	}
	if _, ok := StaticEntry(99); ok {
		t.Fatal("static index 99 accepted")
	}
}

func TestPrefixIntegerVectors(t *testing.T) {
	tests := []struct {
		prefix uint8
		value  uint64
		wire   string
	}{
		{5, 10, "0a"},
		{5, 31, "1f00"},
		{5, 1337, "1f9a0a"},
		{8, 42, "2a"},
		{7, 127, "7f00"},
		{6, 63, "3f00"},
	}
	for _, test := range tests {
		want, err := hex.DecodeString(test.wire)
		if err != nil {
			t.Fatal(err)
		}
		got, err := EncodePrefixInt(nil, test.prefix, test.value)
		if err != nil {
			t.Fatalf("encode(%d): %v", test.value, err)
		}
		if !bytes.Equal(got, want) {
			t.Fatalf("encode(%d) = %x, want %x", test.value, got, want)
		}
		decoded, n, err := DecodePrefixInt(got, test.prefix)
		if err != nil || decoded != test.value || n != len(got) {
			t.Fatalf("decode(%d) = %d, %d, %v", test.value, decoded, n, err)
		}
	}

	overflow := append([]byte{0x1f}, bytes.Repeat([]byte{0xff}, 12)...)
	if _, _, err := DecodePrefixInt(overflow, 5); !errors.Is(err, ErrIntegerOverflow) {
		t.Fatalf("overflow error = %v", err)
	}
	if _, _, err := DecodePrefixInt([]byte{0x1f}, 5); !errors.Is(err, ErrNeedMoreData) {
		t.Fatalf("truncated error = %v", err)
	}
}

func TestHuffmanVectorAndRoundTrip(t *testing.T) {
	encoded := HuffmanEncode("www.example.com")
	want, _ := hex.DecodeString("f1e3c2e5f23a6ba0ab90f4ff")
	if !bytes.Equal(encoded, want) {
		t.Fatalf("HuffmanEncode = %x, want %x", encoded, want)
	}
	decoded, err := HuffmanDecode(encoded)
	if err != nil || string(decoded) != "www.example.com" {
		t.Fatalf("HuffmanDecode = %q, %v", decoded, err)
	}

	all := make([]byte, 256)
	for i := range all {
		all[i] = byte(i)
	}
	roundTrip, err := HuffmanDecode(HuffmanEncode(string(all)))
	if err != nil || !bytes.Equal(roundTrip, all) {
		t.Fatalf("Huffman all-byte round trip failed: %v", err)
	}

	for _, invalid := range [][]byte{{0x00}, {0xff}} {
		if _, err := HuffmanDecode(invalid); !errors.Is(err, ErrInvalidHuffman) {
			t.Fatalf("HuffmanDecode(%x) error = %v", invalid, err)
		}
	}
}

func TestDynamicTableEntryOverheadAndIndices(t *testing.T) {
	table, err := NewDynamicTable(256)
	if err != nil {
		t.Fatal(err)
	}
	if err := table.SetCapacity(256); err != nil {
		t.Fatal(err)
	}
	first, err := table.Insert("a", "b")
	if err != nil {
		t.Fatal(err)
	}
	if first.Size != 34 || table.Size() != 34 || first.AbsoluteIndex != 0 {
		t.Fatalf("first entry/size = %#v / %d", first, table.Size())
	}
	second, err := table.Insert("c", "d")
	if err != nil {
		t.Fatal(err)
	}
	if second.AbsoluteIndex != 1 || table.Size() != 68 {
		t.Fatalf("second entry/size = %#v / %d", second, table.Size())
	}
	got, ok := table.RelativeEntry(table.InsertCount(), 0)
	if !ok || got.AbsoluteIndex != 1 {
		t.Fatalf("relative newest = %#v, %v", got, ok)
	}
	got, ok = table.PostBaseEntry(0, 1)
	if !ok || got.AbsoluteIndex != 1 {
		t.Fatalf("post-base = %#v, %v", got, ok)
	}
	if _, ok := table.AbsoluteEntry(2); ok {
		t.Fatal("out-of-range absolute index accepted")
	}
	if relative, ok := AbsoluteToRelative(7, 5); !ok || relative != 1 {
		t.Fatalf("AbsoluteToRelative = %d, %v", relative, ok)
	}
	if absolute, ok := RelativeToAbsolute(7, 1); !ok || absolute != 5 {
		t.Fatalf("RelativeToAbsolute = %d, %v", absolute, ok)
	}
	if absolute, ok := PostBaseToAbsolute(7, 3); !ok || absolute != 10 {
		t.Fatalf("PostBaseToAbsolute = %d, %v", absolute, ok)
	}
}

func TestRequiredInsertCountWrap(t *testing.T) {
	const current = uint64(200)
	const maxEntries = uint64(128)
	for _, required := range []uint64{73, 74, 128, 200, 255, 256, 257, 328} {
		encoded, err := EncodeRequiredInsertCount(required, current, maxEntries)
		if err != nil {
			t.Fatalf("encode RIC %d: %v", required, err)
		}
		decoded, err := DecodeRequiredInsertCount(encoded, current, maxEntries)
		if err != nil || decoded != required {
			t.Fatalf("RIC %d -> %d -> %d, %v", required, encoded, decoded, err)
		}
	}
	if _, err := EncodeRequiredInsertCount(72, current, maxEntries); err == nil {
		t.Fatal("evicted Required Insert Count accepted")
	}
	if _, err := DecodeRequiredInsertCount(257, current, maxEntries); err == nil {
		t.Fatal("encoded RIC above FullRange accepted")
	}
	if _, err := DecodeRequiredInsertCount(129, 0, maxEntries); err == nil {
		t.Fatal("future RIC outside MaxValue window accepted")
	}
	if got, err := DecodeRequiredInsertCount(128, 0, maxEntries); err != nil || got != 128 {
		t.Fatalf("boundary RIC = %d, %v", got, err)
	}
}

func TestBlockedStreamLimit(t *testing.T) {
	decoder, err := NewDecoder(4096, 2)
	if err != nil {
		t.Fatal(err)
	}
	maxEntries := decoder.DynamicTable().MaxEntries()
	prefix, err := EncodeFieldSectionPrefix(nil, 1, 1, 0, maxEntries)
	if err != nil {
		t.Fatal(err)
	}
	for streamID := uint64(0); streamID < 2; streamID++ {
		_, err := decoder.DecodeFieldSection(streamID, prefix)
		var blocked *BlockedError
		if !errors.As(err, &blocked) || blocked.StreamID != streamID {
			t.Fatalf("stream %d error = %v", streamID, err)
		}
	}
	if decoder.BlockedCount() != 2 {
		t.Fatalf("blocked count = %d", decoder.BlockedCount())
	}
	if _, err := decoder.DecodeFieldSection(2, prefix); !errors.Is(err, ErrDecompressionFailed) {
		t.Fatalf("third blocked stream error = %v", err)
	}
}

func TestDanglingEvictionRejected(t *testing.T) {
	encoder, err := NewEncoder(60, 2)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := encoder.SetDynamicTableCapacity(60); err != nil {
		t.Fatal(err)
	}
	firstInstruction, err := encoder.Insert("a", "b")
	if err != nil {
		t.Fatal(err)
	}
	if len(firstInstruction) == 0 {
		t.Fatal("empty insert instruction")
	}
	if _, err := encoder.EncodeFieldSection(1, []HeaderField{{Name: "a", Value: "b"}}); err != nil {
		t.Fatal(err)
	}
	if encoder.ReferenceCount(0) != 1 {
		t.Fatalf("reference count = %d", encoder.ReferenceCount(0))
	}
	if _, err := encoder.Insert("c", "d"); !errors.Is(err, ErrEvictionBlocked) {
		t.Fatalf("insert over pinned entry error = %v", err)
	}
	if _, err := encoder.SetDynamicTableCapacity(0); !errors.Is(err, ErrEvictionBlocked) {
		t.Fatalf("capacity reduction over pinned entry error = %v", err)
	}
	if encoder.DynamicTable().Size() != 34 {
		t.Fatalf("table changed after rejected eviction: size=%d", encoder.DynamicTable().Size())
	}

	ack, err := AppendSectionAcknowledgment(nil, 1)
	if err != nil {
		t.Fatal(err)
	}
	if err := encoder.HandleDecoderStream(ack); err != nil {
		t.Fatal(err)
	}
	if _, err := encoder.Insert("c", "d"); err != nil {
		t.Fatalf("insert after ack: %v", err)
	}
	if encoder.ReferenceCount(0) != 0 {
		t.Fatalf("reference count after ack = %d", encoder.ReferenceCount(0))
	}
}

func TestForgedDecoderFeedbackAndCapacity(t *testing.T) {
	t.Run("forged section ack", func(t *testing.T) {
		encoder, _ := NewEncoder(1024, 2)
		ack, _ := AppendSectionAcknowledgment(nil, 9)
		if err := encoder.HandleDecoderStream(ack); !errors.Is(err, ErrDecoderStreamError) {
			t.Fatalf("error = %v", err)
		}
	})
	t.Run("zero increment", func(t *testing.T) {
		encoder, _ := NewEncoder(1024, 2)
		if err := encoder.HandleDecoderStream([]byte{0x00}); !errors.Is(err, ErrDecoderStreamError) {
			t.Fatalf("error = %v", err)
		}
	})
	t.Run("increment beyond insert count", func(t *testing.T) {
		encoder, _ := NewEncoder(1024, 2)
		increment, _ := AppendInsertCountIncrement(nil, 1)
		if err := encoder.HandleDecoderStream(increment); !errors.Is(err, ErrDecoderStreamError) {
			t.Fatalf("error = %v", err)
		}
	})
	t.Run("set capacity above advertised maximum", func(t *testing.T) {
		decoder, _ := NewDecoder(128, 2)
		instruction, _ := AppendSetDynamicTableCapacity(nil, 129)
		if _, err := decoder.ProcessEncoderStream(instruction); !errors.Is(err, ErrEncoderStreamError) {
			t.Fatalf("error = %v", err)
		}
	})

	t.Run("control stream buffer limit", func(t *testing.T) {
		decoder, err := NewDecoderWithConfig(DecoderConfig{
			MaxTableCapacity:       128,
			BlockedStreams:         2,
			MaxEncoderStreamBuffer: 4,
		})
		if err != nil {
			t.Fatal(err)
		}
		if _, err := decoder.ProcessEncoderStream([]byte{0x1f, 0x80, 0x80, 0x80, 0x00}); !errors.Is(err, ErrEncoderStreamError) {
			t.Fatalf("error = %v", err)
		}
	})
}

func TestNonCanonicalRequiredInsertCountRejected(t *testing.T) {
	decoder, _ := NewDecoder(4096, 2)
	capacity, _ := AppendSetDynamicTableCapacity(nil, 4096)
	instruction, _ := AppendInsertWithLiteralName(nil, "x", "y")
	if _, err := decoder.ProcessEncoderStream(append(capacity, instruction...)); err != nil {
		t.Fatal(err)
	}
	prefix, err := EncodeFieldSectionPrefix(nil, 1, 1, decoder.InsertCount(), decoder.DynamicTable().MaxEntries())
	if err != nil {
		t.Fatal(err)
	}
	// Static :method GET with a Required Insert Count that is not the maximum
	// referenced dynamic index + 1.
	block := append(prefix, 0xd1)
	if _, err := decoder.DecodeFieldSection(1, block); !errors.Is(err, ErrDecompressionFailed) {
		t.Fatalf("non-canonical RIC error = %v", err)
	}
}

func TestIllegalFieldIndicesRejected(t *testing.T) {
	t.Run("static index out of range", func(t *testing.T) {
		decoder, _ := NewDecoder(4096, 2)
		block := []byte{0x00, 0x00, 0xff, 0x24} // static index 99
		if _, err := decoder.DecodeFieldSection(1, block); !errors.Is(err, ErrDecompressionFailed) {
			t.Fatalf("error = %v", err)
		}
	})
	t.Run("dynamic index without entry", func(t *testing.T) {
		decoder, _ := NewDecoder(4096, 2)
		block := []byte{0x00, 0x00, 0x80} // dynamic relative index 0 at Base 0
		if _, err := decoder.DecodeFieldSection(1, block); !errors.Is(err, ErrDecompressionFailed) {
			t.Fatalf("error = %v", err)
		}
	})
}

func TestLiteralNameFormsAndSensitiveFlag(t *testing.T) {
	encoder, _ := NewEncoder(4096, 2)
	decoder, _ := NewDecoder(4096, 2)
	_ = mustCapacity(t, encoder, 4096)

	fields := []HeaderField{
		{Name: ":authority", Value: "sensitive.example", Sensitive: true},
		{Name: "x-private", Value: "secret", Sensitive: true},
		{Name: "content-type", Value: "application/custom"},
	}
	block := mustEncodeSection(t, encoder, 1, fields)
	decoded, err := decoder.DecodeFieldSection(1, block)
	if err != nil {
		t.Fatal(err)
	}
	assertFields(t, decoded, fields)
}

func TestLiteralDynamicNameReferenceRoundTrip(t *testing.T) {
	encoder, _ := NewEncoder(4096, 2)
	decoder, _ := NewDecoder(4096, 2)
	capacity := mustCapacity(t, encoder, 4096)
	insert := mustInsert(t, encoder, "x-custom", "stored")
	if _, err := decoder.ProcessEncoderStream(append(capacity, insert...)); err != nil {
		t.Fatal(err)
	}

	fields := []HeaderField{{Name: "x-custom", Value: "different"}}
	block := mustEncodeSection(t, encoder, 1, fields)
	decoded, err := decoder.DecodeFieldSection(1, block)
	if err != nil {
		t.Fatal(err)
	}
	assertFields(t, decoded, fields)
}

func TestPostBaseFieldLines(t *testing.T) {
	decoder, _ := NewDecoder(4096, 2)
	capacity, _ := AppendSetDynamicTableCapacity(nil, 4096)
	first, _ := AppendInsertWithLiteralName(nil, "old", "one")
	second, _ := AppendInsertWithLiteralName(nil, "new", "two")
	if _, err := decoder.ProcessEncoderStream(append(append(capacity, first...), second...)); err != nil {
		t.Fatal(err)
	}

	prefix, err := EncodeFieldSectionPrefix(nil, 2, 0, decoder.InsertCount(), decoder.DynamicTable().MaxEntries())
	if err != nil {
		t.Fatal(err)
	}
	indexed := append(append([]byte{}, prefix...), 0x11) // post-base index 1
	fields, err := decoder.DecodeFieldSection(1, indexed)
	if err != nil {
		t.Fatal(err)
	}
	assertFields(t, fields, []HeaderField{{Name: "new", Value: "two"}})

	prefix, _ = EncodeFieldSectionPrefix(nil, 2, 0, decoder.InsertCount(), decoder.DynamicTable().MaxEntries())
	nameRef := append(append([]byte{}, prefix...), 0x01) // post-base name index 1, never-index 0
	nameRef, _ = EncodeString(nameRef, "literal-value", false)
	fields, err = decoder.DecodeFieldSection(2, nameRef)
	if err != nil {
		t.Fatal(err)
	}
	assertFields(t, fields, []HeaderField{{Name: "new", Value: "literal-value"}})
}

func TestEvictedDynamicReferenceRejected(t *testing.T) {
	encoder, _ := NewEncoder(4096, 2)
	decoder, _ := NewDecoder(4096, 2)
	_ = mustCapacity(t, encoder, 34)
	insert := mustInsert(t, encoder, "a", "b")
	block := mustEncodeSection(t, encoder, 1, []HeaderField{{Name: "a", Value: "b"}})

	capacity, _ := AppendSetDynamicTableCapacity(nil, 34)
	if _, err := decoder.ProcessEncoderStream(append(capacity, insert...)); err != nil {
		t.Fatal(err)
	}
	next, err := AppendInsertWithLiteralName(nil, "c", "d")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := decoder.ProcessEncoderStream(next); err != nil {
		t.Fatal(err)
	}
	if _, err := decoder.DecodeFieldSection(1, block); !errors.Is(err, ErrDecompressionFailed) {
		t.Fatalf("evicted dynamic reference error = %v", err)
	}
}

func TestOutOfOrderBlockedStreamsAndLoopback(t *testing.T) {
	encoder, err := NewEncoder(1024, 4)
	if err != nil {
		t.Fatal(err)
	}
	decoder, err := NewDecoder(1024, 4)
	if err != nil {
		t.Fatal(err)
	}
	capacity := mustCapacity(t, encoder, 1024)
	insertOne := mustInsert(t, encoder, "x", "one")
	insertTwo := mustInsert(t, encoder, "y", "two")

	fieldsOne := []HeaderField{{Name: "x", Value: "one"}, {Name: ":method", Value: "GET"}}
	fieldsTwo := []HeaderField{{Name: "y", Value: "two"}, {Name: ":path", Value: "/"}}
	blockOne := mustEncodeSection(t, encoder, 10, fieldsOne)
	blockTwo := mustEncodeSection(t, encoder, 20, fieldsTwo)

	// Header blocks arrive before any encoder stream instructions.
	if _, err := decoder.DecodeFieldSection(20, blockTwo); !errors.Is(err, ErrBlocked) {
		t.Fatalf("stream 20 error = %v", err)
	}
	if _, err := decoder.DecodeFieldSection(10, blockOne); !errors.Is(err, ErrBlocked) {
		t.Fatalf("stream 10 error = %v", err)
	}
	if decoder.BlockedCount() != 2 {
		t.Fatalf("blocked count = %d", decoder.BlockedCount())
	}

	encoderStream := append(append(append([]byte{}, capacity...), insertOne...), insertTwo...)
	released, err := decoder.ProcessEncoderStream(encoderStream)
	if err != nil {
		t.Fatal(err)
	}
	if len(released) != 2 {
		t.Fatalf("released = %d, want 2", len(released))
	}
	if released[0].StreamID != 10 || released[1].StreamID != 20 {
		t.Fatalf("release order = %d, %d", released[0].StreamID, released[1].StreamID)
	}
	assertFields(t, released[0].Fields, fieldsOne)
	assertFields(t, released[1].Fields, fieldsTwo)
	if decoder.BlockedCount() != 0 {
		t.Fatalf("blocked count after release = %d", decoder.BlockedCount())
	}

	feedback := decoder.TakeDecoderStreamInstructions()
	if err := encoder.HandleDecoderStream(feedback); err != nil {
		t.Fatalf("feedback: %v", err)
	}
	if encoder.PendingStreams() != 0 {
		t.Fatalf("encoder pending streams = %d", encoder.PendingStreams())
	}
	if encoder.KnownReceivedCount() != 2 {
		t.Fatalf("known received = %d", encoder.KnownReceivedCount())
	}
}

func TestControlStreamFragmentation(t *testing.T) {
	encoder, _ := NewEncoder(4096, 2)
	decoder, _ := NewDecoder(4096, 2)
	capacity := mustCapacity(t, encoder, 4096)
	insert := mustInsert(t, encoder, "fragmented", "value")
	encoderStream := append(capacity, insert...)
	for i := range encoderStream {
		if _, err := decoder.ProcessEncoderStream(encoderStream[i : i+1]); err != nil {
			t.Fatalf("encoder stream byte %d: %v", i, err)
		}
	}
	if decoder.InsertCount() != 1 {
		t.Fatalf("insert count = %d", decoder.InsertCount())
	}

	block := mustEncodeSection(t, encoder, 7, []HeaderField{{Name: "fragmented", Value: "value"}})
	if _, err := decoder.DecodeFieldSection(7, block); err != nil {
		t.Fatal(err)
	}
	feedback := decoder.TakeDecoderStreamInstructions()
	for i := range feedback {
		if err := encoder.HandleDecoderStream(feedback[i : i+1]); err != nil {
			t.Fatalf("decoder stream byte %d: %v", i, err)
		}
	}
	if encoder.PendingStreams() != 0 {
		t.Fatalf("pending streams = %d", encoder.PendingStreams())
	}
}

func TestBlockedStreamCancellationReleasesReferences(t *testing.T) {
	encoder, _ := NewEncoder(4096, 2)
	decoder, _ := NewDecoder(4096, 2)
	_ = mustCapacity(t, encoder, 4096)
	_ = mustInsert(t, encoder, "cancel", "me")
	block := mustEncodeSection(t, encoder, 5, []HeaderField{{Name: "cancel", Value: "me"}})

	if _, err := decoder.DecodeFieldSection(5, block); !errors.Is(err, ErrBlocked) {
		t.Fatalf("block error = %v", err)
	}
	if err := decoder.CancelStream(5); err != nil {
		t.Fatal(err)
	}
	feedback := decoder.TakeDecoderStreamInstructions()
	if err := encoder.HandleDecoderStream(feedback); err != nil {
		t.Fatal(err)
	}
	if encoder.ReferenceCount(0) != 0 || encoder.PendingStreams() != 0 {
		t.Fatalf("reference not released: count=%d pending=%d", encoder.ReferenceCount(0), encoder.PendingStreams())
	}
}

func TestEncoderStreamAllInstructions(t *testing.T) {
	encoder, _ := NewEncoder(4096, 4)
	decoder, _ := NewDecoder(4096, 4)
	capacity := mustCapacity(t, encoder, 4096)
	literal := mustInsert(t, encoder, "alpha", "one")
	staticName, err := encoder.InsertWithNameReference(true, 0, "example.test") // :authority
	if err != nil {
		t.Fatal(err)
	}
	dynamicName, err := encoder.InsertWithNameReference(false, 0, "two")
	if err != nil {
		t.Fatal(err)
	}
	duplicate, err := encoder.Duplicate(2)
	if err != nil {
		t.Fatal(err)
	}
	stream := append(append(append(append(append([]byte{}, capacity...), literal...), staticName...), dynamicName...), duplicate...)
	if _, err := decoder.ProcessEncoderStream(stream); err != nil {
		t.Fatal(err)
	}
	if decoder.InsertCount() != 4 {
		t.Fatalf("insert count = %d", decoder.InsertCount())
	}
	entry, ok := decoder.DynamicTable().AbsoluteEntry(3)
	if !ok || entry.Name != "alpha" || entry.Value != "one" {
		t.Fatalf("duplicate entry = %#v, %v", entry, ok)
	}
	entry, ok = decoder.DynamicTable().AbsoluteEntry(1)
	if !ok || entry.Name != ":authority" || entry.Value != "example.test" {
		t.Fatalf("static-name entry = %#v, %v", entry, ok)
	}

	instructions := map[string]struct {
		wire []byte
		kind EncoderInstructionKind
	}{
		"literal":     {literal, EncoderInsertWithLiteralName},
		"static-name": {staticName, EncoderInsertWithNameReference},
		"duplicate":   {duplicate, EncoderDuplicate},
	}
	for name, test := range instructions {
		wire := test.wire
		parsed, n, err := DecodeEncoderInstruction(wire)
		if err != nil || n != len(wire) || parsed.Kind != test.kind {
			t.Fatalf("%s instruction parse = %d/%d, %v", name, n, len(wire), err)
		}
	}
}
