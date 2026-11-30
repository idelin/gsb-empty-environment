package arrowipc

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"math/rand"
	"testing"
)

func TestFrameNativeFlatBufferLayout(t *testing.T) {
	schema := Schema{Fields: []Field{{Name: "s", Nullable: true, Type: TypeUtf8}}}
	batch := RecordBatch{
		Length: 2,
		Columns: []*Array{
			NewUtf8Strings([]string{"one", "two"}, nil, 0),
		},
	}
	frameBytes, err := MarshalRecordBatch(schema, batch)
	if err != nil {
		t.Fatal(err)
	}
	frame, err := ReadFrame(bytes.NewReader(frameBytes))
	if err != nil {
		t.Fatal(err)
	}
	if frame.Message.HeaderType != MessageRecordBatch {
		t.Fatalf("header type = %d", frame.Message.HeaderType)
	}
	if frame.Message.BodyLength != int64(len(frame.Body)) {
		t.Fatalf("bodyLength=%d body=%d", frame.Message.BodyLength, len(frame.Body))
	}
	if len(frame.Metadata)%8 != 0 {
		t.Fatalf("metadata is not 8-byte padded: %d", len(frame.Metadata))
	}
	if (FramePrefixSize+len(frame.Metadata))%64 != 0 {
		t.Fatalf("body does not start on a 64-byte boundary")
	}

	// Walk the raw FlatBuffers vtable independently of ParseMessage.
	metadata := frame.Metadata
	root := int(binary.LittleEndian.Uint32(metadata))
	if root < 4 || root >= len(metadata) {
		t.Fatalf("invalid root offset %d", root)
	}
	soffset := int32(binary.LittleEndian.Uint32(metadata[root:]))
	if soffset <= 0 {
		t.Fatalf("root vtable offset must point backwards: %d", soffset)
	}
	vtable := root - int(soffset)
	vtableSize := int(binary.LittleEndian.Uint16(metadata[vtable:]))
	tableSize := int(binary.LittleEndian.Uint16(metadata[vtable+2:]))
	if vtableSize < 6 || tableSize < 4 {
		t.Fatalf("invalid vtable/table sizes %d/%d", vtableSize, tableSize)
	}
	if vtable+vtableSize > root || root+tableSize > len(metadata) {
		t.Fatalf("vtable/table exceed metadata")
	}
	headerTypePos := vtable + 4 + 2*1
	headerTypeOffset := int(binary.LittleEndian.Uint16(metadata[headerTypePos:]))
	if headerTypeOffset == 0 || root+headerTypeOffset >= len(metadata) {
		t.Fatalf("header_type slot is missing")
	}
	if got := metadata[root+headerTypeOffset]; got != messageHeaderRecordBatch {
		t.Fatalf("native header_type = %d, want %d", got, messageHeaderRecordBatch)
	}

	for i, region := range frame.Message.RecordBatch.Buffers {
		if region.Offset%64 != 0 {
			t.Errorf("buffer %d offset %d is not 64-byte aligned", i, region.Offset)
		}
		if region.Length != 0 && region.Offset+region.Length > int64(len(frame.Body)) {
			t.Errorf("buffer %d exceeds body", i)
		}
	}
}

func TestEOSAndTruncatedFrames(t *testing.T) {
	if got := EOS(); !bytes.Equal(got, []byte{0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0}) {
		t.Fatalf("EOS bytes = %x", got)
	}
	if _, err := ReadFrame(bytes.NewReader(EOS())); !errors.Is(err, ErrEndOfStream) || !errors.Is(err, io.EOF) {
		t.Fatalf("EOS error = %v", err)
	}
	if _, err := ReadFrame(bytes.NewReader(nil)); !errors.Is(err, io.EOF) {
		t.Fatalf("empty reader error = %v", err)
	}

	schema := Schema{Fields: []Field{{Name: "i", Type: TypeInt32}}}
	batch := RecordBatch{Length: 1, Columns: []*Array{NewInt32Array([]int32{7}, nil, 0)}}
	frameBytes, err := MarshalRecordBatch(schema, batch)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ReadFrame(bytes.NewReader(frameBytes[:len(frameBytes)-1])); !errors.Is(err, ErrTruncated) {
		t.Fatalf("truncated body error = %v", err)
	}

	tooLong := append([]byte(nil), frameBytes...)
	binary.LittleEndian.PutUint32(tooLong[4:8], MaxMetadataSize+1)
	if _, err := ReadFrame(bytes.NewReader(tooLong)); !errors.Is(err, ErrInvalidFrame) {
		t.Fatalf("oversized metadata error = %v", err)
	}

	badRoot := append([]byte(nil), frameBytes...)
	binary.LittleEndian.PutUint32(badRoot[8:12], uint32(len(badRoot)+100))
	if _, err := ReadFrame(bytes.NewReader(badRoot)); !errors.Is(err, ErrInvalidFrame) {
		t.Fatalf("bad root error = %v", err)
	}

	badBuffer := RecordBatchMessage{
		Length: 1,
		Nodes:  []FieldNode{{Length: 1, NullCount: 0}},
		Buffers: []BufferRegion{
			{Offset: 0, Length: 0},
			{Offset: 1 << 20, Length: 4},
		},
	}
	if _, err := DecodeRecordBatch(schema, badBuffer, []byte{1, 2, 3, 4}, nil); !errors.Is(err, ErrInvalidFrame) {
		t.Fatalf("out-of-bounds buffer error = %v", err)
	}
}

func TestFlatBufferEnumAndVTableValidation(t *testing.T) {
	data, err := MarshalSchema(Schema{Fields: []Field{{Name: "i", Type: TypeInt32}}})
	if err != nil {
		t.Fatal(err)
	}
	frame, err := ReadFrame(bytes.NewReader(data))
	if err != nil {
		t.Fatal(err)
	}
	metadata := append([]byte(nil), frame.Metadata...)
	root := int(binary.LittleEndian.Uint32(metadata))
	vtable := root - int(int32(binary.LittleEndian.Uint32(metadata[root:])))

	headerTypeEntry := vtable + 4 + 2
	headerTypeOffset := int(binary.LittleEndian.Uint16(metadata[headerTypeEntry:]))
	if headerTypeOffset == 0 {
		t.Fatal("header_type field not present")
	}
	metadata[root+headerTypeOffset] = 99
	if _, err := ParseMessage(metadata); !errors.Is(err, ErrInvalidFrame) {
		t.Fatalf("invalid header enum error = %v", err)
	}

	metadata = append([]byte(nil), frame.Metadata...)
	root = int(binary.LittleEndian.Uint32(metadata))
	vtable = root - int(int32(binary.LittleEndian.Uint32(metadata[root:])))
	binary.LittleEndian.PutUint16(metadata[vtable+4:], 0xfffe)
	if _, err := ParseMessage(metadata); !errors.Is(err, ErrInvalidFrame) {
		t.Fatalf("out-of-table field error = %v", err)
	}
}

func TestMalformedInputsDoNotPanic(t *testing.T) {
	random := rand.New(rand.NewSource(7))
	for i := 0; i < 2000; i++ {
		data := make([]byte, random.Intn(256))
		if _, err := random.Read(data); err != nil {
			t.Fatal(err)
		}
		_, _ = ParseMessage(data)
		_, _ = ReadFrame(bytes.NewReader(data))
	}
}
