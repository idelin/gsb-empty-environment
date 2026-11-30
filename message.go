package arrowipc

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math"
)

const (
	// ContinuationMarker is the 32-bit marker that prefixes every standard IPC
	// message frame.
	ContinuationMarker uint32 = 0xFFFFFFFF
	// FramePrefixSize is the continuation marker plus the int32 metadata size.
	FramePrefixSize = 8
	// MaxMetadataSize bounds allocations made from untrusted frame headers.
	MaxMetadataSize = 64 << 20
	// MaxBodySize bounds allocations made from untrusted message metadata.
	MaxBodySize int64 = 1 << 31
)

// MessageType is the Arrow MessageHeader union discriminator.
type MessageType uint8

const (
	MessageSchema          MessageType = 1
	MessageDictionaryBatch MessageType = 2
	MessageRecordBatch     MessageType = 3
)

// FieldNode is the Arrow FieldNode struct. A node is emitted for every array,
// including nested Struct and List arrays.
type FieldNode struct {
	Length    int64
	NullCount int64
}

// BufferRegion records the exact byte extent of one buffer inside the message
// body. Offsets are relative to the body and are 64-byte aligned when written
// by this package.
type BufferRegion struct {
	Offset int64
	Length int64
}

// RecordBatchMessage is the FlatBuffers RecordBatch table without its body.
type RecordBatchMessage struct {
	Length  int64
	Nodes   []FieldNode
	Buffers []BufferRegion
}

// DictionaryBatchMessage is the FlatBuffers DictionaryBatch table.
type DictionaryBatchMessage struct {
	ID      int64
	IsDelta bool
	Data    RecordBatchMessage
}

// Message is a decoded Arrow IPC Message table.
type Message struct {
	Version     int16
	HeaderType  MessageType
	BodyLength  int64
	Schema      *Schema
	Dictionary  *DictionaryBatchMessage
	RecordBatch *RecordBatchMessage
}

// Frame is one complete IPC message frame.
type Frame struct {
	Metadata []byte
	Body     []byte
	Message  *Message
}

// EOS returns the canonical Arrow IPC end-of-stream marker:
// 0xFFFFFFFF followed by a zero metadata length.
func EOS() []byte {
	return []byte{0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00}
}

// MarshalSchema encodes a Schema message frame.
func MarshalSchema(schema Schema) ([]byte, error) {
	if err := validateSchema(schema); err != nil {
		return nil, err
	}
	b := newFBBuilder()
	schemaOffset, err := buildSchemaTable(b, schema)
	if err != nil {
		return nil, err
	}
	return b.finishMessage(messageHeaderSchema, schemaOffset, nil)
}

// MarshalRecordBatch encodes a RecordBatch message frame and appends no EOS.
// Use StreamWriter or EOS for a complete stream.
func MarshalRecordBatch(schema Schema, batch RecordBatch) ([]byte, error) {
	body, rb, err := encodeRecordBatch(schema, batch)
	if err != nil {
		return nil, err
	}
	b := newFBBuilder()
	recordBatchOffset := buildRecordBatchTable(b, rb)
	return b.finishMessage(messageHeaderRecordBatch, recordBatchOffset, body)
}

// MarshalDictionaryBatch encodes one dictionary batch frame. values is the
// dictionary value array, not an index array.
func MarshalDictionaryBatch(id int64, isDelta bool, values *Array) ([]byte, error) {
	body, rb, err := encodeDictionaryPool(values)
	if err != nil {
		return nil, err
	}
	b := newFBBuilder()
	recordBatchOffset := buildRecordBatchTable(b, rb)
	b.startObject(3)
	b.prependInt64Slot(0, id, 0)
	b.prependUOffsetSlot(1, recordBatchOffset)
	b.prependBoolSlot(2, isDelta)
	dictionaryOffset := b.endObject()
	return b.finishMessage(messageHeaderDictionaryBatch, dictionaryOffset, body)
}

func (b *fbBuilder) finishMessage(headerType uint8, header int, body []byte) ([]byte, error) {
	b.startObject(5)
	b.prependInt16Slot(0, metadataVersionV5, 0)
	b.prependUint8Slot(1, headerType, 0)
	b.prependUOffsetSlot(2, header)
	b.prependInt64Slot(3, int64(len(body)), 0)
	messageOffset := b.endObject()
	metadata := b.finish(messageOffset)

	// Metadata is padded to 8 bytes. Choosing a length congruent to 56 modulo
	// 64 additionally makes the body start 64-byte aligned after the 8-byte
	// frame prefix.
	paddedLen := alignTo(len(metadata), 8)
	for paddedLen%64 != 56 {
		paddedLen += 8
	}
	padded := make([]byte, paddedLen)
	copy(padded, metadata)

	frame := make([]byte, FramePrefixSize+len(padded)+len(body))
	binary.LittleEndian.PutUint32(frame[0:4], ContinuationMarker)
	if paddedLen > math.MaxInt32 {
		return nil, fmt.Errorf("%w: metadata too large", ErrInvalidFrame)
	}
	binary.LittleEndian.PutUint32(frame[4:8], uint32(paddedLen))
	copy(frame[8:], padded)
	copy(frame[8+paddedLen:], body)
	return frame, nil
}

func buildRecordBatchTable(b *fbBuilder, rb RecordBatchMessage) int {
	nodes := b.createFieldNodeVector(rb.Nodes)
	buffers := b.createBufferVector(rb.Buffers)
	b.startObject(5)
	b.prependInt64Slot(0, rb.Length, 0)
	b.prependUOffsetSlot(1, nodes)
	b.prependUOffsetSlot(2, buffers)
	return b.endObject()
}

// ParseMessage decodes the flatbuffer Message table in metadata.
func ParseMessage(metadata []byte) (*Message, error) {
	root, err := openFBRoot(metadata)
	if err != nil {
		return nil, err
	}
	version, err := root.int16(0, 0)
	if err != nil {
		return nil, err
	}
	if version < 0 || version > metadataVersionV5 {
		return nil, fmt.Errorf("%w: unsupported metadata version %d", ErrInvalidFrame, version)
	}
	headerType, err := root.uint8(1, 0)
	if err != nil {
		return nil, err
	}
	bodyLength, err := root.int64(3, 0)
	if err != nil {
		return nil, err
	}
	if bodyLength < 0 || bodyLength > MaxBodySize {
		return nil, fmt.Errorf("%w: invalid body length %d", ErrInvalidFrame, bodyLength)
	}
	header, ok, err := root.table(2)
	if err != nil {
		return nil, err
	}
	if !ok {
		return nil, fmt.Errorf("%w: message header missing", ErrInvalidFrame)
	}

	message := &Message{
		Version:    version,
		HeaderType: MessageType(headerType),
		BodyLength: bodyLength,
	}
	switch MessageType(headerType) {
	case MessageSchema:
		if bodyLength != 0 {
			return nil, fmt.Errorf("%w: schema message has a body", ErrInvalidFrame)
		}
		message.Schema, err = parseSchemaTable(header)
	case MessageDictionaryBatch:
		message.Dictionary, err = parseDictionaryBatchTable(header, bodyLength)
	case MessageRecordBatch:
		message.RecordBatch, err = parseRecordBatchTable(header, bodyLength)
	default:
		return nil, fmt.Errorf("%w: unsupported message header %d", ErrInvalidFrame, headerType)
	}
	if err != nil {
		return nil, err
	}
	if message.BodyLength == 0 && message.RecordBatch != nil && len(message.RecordBatch.Buffers) > 0 {
		for _, buffer := range message.RecordBatch.Buffers {
			if buffer.Length != 0 {
				return nil, fmt.Errorf("%w: non-empty buffer in zero-length body", ErrInvalidFrame)
			}
		}
	}
	if message.BodyLength == 0 && message.Dictionary != nil {
		for _, buffer := range message.Dictionary.Data.Buffers {
			if buffer.Length != 0 {
				return nil, fmt.Errorf("%w: non-empty dictionary buffer in zero-length body", ErrInvalidFrame)
			}
		}
	}
	return message, nil
}

func parseRecordBatchTable(t fbTable, bodyLength int64) (*RecordBatchMessage, error) {
	length, err := t.int64(0, 0)
	if err != nil {
		return nil, err
	}
	if length < 0 || length > math.MaxInt32 {
		return nil, fmt.Errorf("%w: invalid batch length %d", ErrInvalidFrame, length)
	}

	nodeStart, nodeCount, _, err := t.structVector(1, 16)
	if err != nil {
		return nil, err
	}
	nodes := make([]FieldNode, nodeCount)
	for i := 0; i < nodeCount; i++ {
		pos := nodeStart + i*16
		nodeLength := int64(binary.LittleEndian.Uint64(t.buf[pos:]))
		nullCount := int64(binary.LittleEndian.Uint64(t.buf[pos+8:]))
		if nodeLength < 0 || nullCount < 0 || nullCount > nodeLength {
			return nil, fmt.Errorf("%w: invalid field node %d", ErrInvalidFrame, i)
		}
		nodes[i] = FieldNode{Length: nodeLength, NullCount: nullCount}
	}

	bufferStart, bufferCount, _, err := t.structVector(2, 16)
	if err != nil {
		return nil, err
	}
	buffers := make([]BufferRegion, bufferCount)
	var previousEnd int64
	for i := 0; i < bufferCount; i++ {
		pos := bufferStart + i*16
		offset := int64(binary.LittleEndian.Uint64(t.buf[pos:]))
		bufferLength := int64(binary.LittleEndian.Uint64(t.buf[pos+8:]))
		if offset < 0 || bufferLength < 0 || offset%8 != 0 {
			return nil, fmt.Errorf("%w: invalid buffer %d offset/length", ErrInvalidFrame, i)
		}
		if offset > bodyLength || bufferLength > bodyLength-offset {
			return nil, fmt.Errorf("%w: buffer %d exceeds body", ErrInvalidFrame, i)
		}
		if offset < previousEnd {
			return nil, fmt.Errorf("%w: buffer %d overlaps previous buffer", ErrInvalidFrame, i)
		}
		buffers[i] = BufferRegion{Offset: offset, Length: bufferLength}
		previousEnd = offset + bufferLength
	}

	if _, ok, err := t.table(3); err != nil {
		return nil, err
	} else if ok {
		return nil, fmt.Errorf("%w: compressed bodies are not supported", ErrInvalidFrame)
	}
	if variadic, ok, err := t.uoffsetVector(4); err != nil {
		return nil, err
	} else if ok && len(variadic) > 0 {
		return nil, fmt.Errorf("%w: variadic buffers are not supported", ErrInvalidFrame)
	}

	return &RecordBatchMessage{Length: length, Nodes: nodes, Buffers: buffers}, nil
}

func parseDictionaryBatchTable(t fbTable, bodyLength int64) (*DictionaryBatchMessage, error) {
	id, err := t.int64(0, 0)
	if err != nil {
		return nil, err
	}
	dataTable, ok, err := t.table(1)
	if err != nil {
		return nil, err
	}
	if !ok {
		return nil, fmt.Errorf("%w: dictionary RecordBatch missing", ErrInvalidFrame)
	}
	data, err := parseRecordBatchTable(dataTable, bodyLength)
	if err != nil {
		return nil, err
	}
	isDelta, err := t.bool(2)
	if err != nil {
		return nil, err
	}
	return &DictionaryBatchMessage{ID: id, IsDelta: isDelta, Data: *data}, nil
}

// ReadFrame reads exactly one framed IPC message. A clean EOF before any byte
// is reported as io.EOF. The Arrow EOS marker is reported as ErrEndOfStream.
func ReadFrame(r io.Reader) (*Frame, error) {
	var prefix [4]byte
	n, err := io.ReadFull(r, prefix[:])
	if err != nil {
		if errors.Is(err, io.EOF) && n == 0 {
			return nil, io.EOF
		}
		return nil, fmt.Errorf("%w: reading frame prefix: %w", ErrTruncated, err)
	}

	hasMarker := binary.LittleEndian.Uint32(prefix[:]) == ContinuationMarker
	var metadataLength uint32
	if hasMarker {
		var lengthBytes [4]byte
		if _, err := io.ReadFull(r, lengthBytes[:]); err != nil {
			return nil, fmt.Errorf("%w: reading metadata length: %w", ErrTruncated, err)
		}
		metadataLength = binary.LittleEndian.Uint32(lengthBytes[:])
	} else {
		// Legacy pre-0.15 framing used the four byte length directly.
		metadataLength = binary.LittleEndian.Uint32(prefix[:])
	}
	if metadataLength == 0 {
		if hasMarker {
			return nil, ErrEndOfStream
		}
		return nil, fmt.Errorf("%w: zero metadata length without continuation marker", ErrInvalidFrame)
	}
	if metadataLength > MaxMetadataSize {
		return nil, fmt.Errorf("%w: metadata length %d exceeds limit", ErrInvalidFrame, metadataLength)
	}
	if metadataLength%8 != 0 {
		return nil, fmt.Errorf("%w: metadata length %d is not 8-byte aligned", ErrInvalidFrame, metadataLength)
	}
	metadata := make([]byte, int(metadataLength))
	if _, err := io.ReadFull(r, metadata); err != nil {
		return nil, fmt.Errorf("%w: reading metadata: %w", ErrTruncated, err)
	}
	message, err := ParseMessage(metadata)
	if err != nil {
		return nil, err
	}
	if message.BodyLength > MaxBodySize || message.BodyLength > int64(maxInt()) {
		return nil, fmt.Errorf("%w: body length %d exceeds limit", ErrInvalidFrame, message.BodyLength)
	}
	body := make([]byte, int(message.BodyLength))
	if _, err := io.ReadFull(r, body); err != nil {
		return nil, fmt.Errorf("%w: reading body: %w", ErrTruncated, err)
	}
	return &Frame{Metadata: metadata, Body: body, Message: message}, nil
}

func maxInt() int {
	return int(^uint(0) >> 1)
}

func alignTo(value, alignment int) int {
	if alignment <= 1 {
		return value
	}
	remainder := value % alignment
	if remainder == 0 {
		return value
	}
	return value + alignment - remainder
}

func bufferBytes(body []byte, region BufferRegion) ([]byte, error) {
	if region.Offset < 0 || region.Length < 0 {
		return nil, fmt.Errorf("%w: negative buffer extent", ErrInvalidFrame)
	}
	if region.Offset > int64(len(body)) || region.Length > int64(len(body))-region.Offset {
		return nil, fmt.Errorf("%w: buffer [%d,%d) outside body", ErrInvalidFrame, region.Offset, region.Offset+region.Length)
	}
	return body[region.Offset : region.Offset+region.Length], nil
}
