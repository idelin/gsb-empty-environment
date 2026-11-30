package arrowipc

import (
	"encoding/binary"
	"fmt"
	"math"
	"unicode/utf8"
)

// RecordBatch is a decoded or to-be-encoded Arrow record batch. Columns are in
// schema field order.
type RecordBatch struct {
	Length  int
	Columns []*Array
}

// Slice returns a zero-copy batch view. Nested validity bit offsets are
// retained and are repacked by the serializer.
func (b RecordBatch) Slice(offset, length int) (*RecordBatch, error) {
	if offset < 0 || length < 0 || offset > b.Length || length > b.Length-offset {
		return nil, fmt.Errorf("%w: batch slice [%d,%d) outside length %d", ErrInvalidData, offset, offset+length, b.Length)
	}
	result := &RecordBatch{Length: length, Columns: make([]*Array, len(b.Columns))}
	for i, column := range b.Columns {
		if column == nil {
			return nil, fmt.Errorf("%w: nil column %d", ErrInvalidData, i)
		}
		sliced, err := column.Slice(offset, length)
		if err != nil {
			return nil, fmt.Errorf("column %d: %w", i, err)
		}
		result.Columns[i] = sliced
	}
	return result, nil
}

// Validate checks batch shape against a schema without encoding a body.
func (b RecordBatch) Validate(schema Schema) error {
	if err := validateSchema(schema); err != nil {
		return err
	}
	if b.Length < 0 {
		return fmt.Errorf("%w: negative batch length", ErrInvalidData)
	}
	if len(b.Columns) != len(schema.Fields) {
		return fmt.Errorf("%w: %d columns for %d fields", ErrInvalidData, len(b.Columns), len(schema.Fields))
	}
	for i, column := range b.Columns {
		if column == nil {
			return fmt.Errorf("%w: nil column %d", ErrInvalidData, i)
		}
		if column.Length != b.Length {
			return fmt.Errorf("%w: column %d length mismatch", ErrInvalidData, i)
		}
		if err := validateArrayAgainstField(column, &schema.Fields[i]); err != nil {
			return fmt.Errorf("column %d: %w", i, err)
		}
	}
	return nil
}

func validateArrayAgainstField(array *Array, field *Field) error {
	if err := array.validateView(); err != nil {
		return err
	}
	if array.Type != field.Type {
		return fmt.Errorf("%w: array type %s != field type %s", ErrInvalidData, array.Type, field.Type)
	}
	if countNulls(array.Validity, array.ValidityOffset, array.Length) != array.NullCount {
		return fmt.Errorf("%w: null_count does not match bitmap", ErrInvalidData)
	}
	if field.Dictionary != nil {
		if !array.IsDictionary || array.DictionaryID != field.Dictionary.ID ||
			array.IndexType != field.Dictionary.IndexType {
			return fmt.Errorf("%w: dictionary metadata mismatch", ErrInvalidData)
		}
		return nil
	}
	if array.IsDictionary {
		return fmt.Errorf("%w: unexpected dictionary array", ErrInvalidData)
	}
	switch array.Type {
	case TypeList:
		if len(field.Children) != 1 || len(array.Children) != 1 {
			return fmt.Errorf("%w: list child count mismatch", ErrInvalidData)
		}
		start := int(array.Offsets[array.ValueOffset])
		end := int(array.Offsets[array.ValueOffset+array.Length])
		child, err := array.Children[0].Slice(start, end-start)
		if err != nil {
			return err
		}
		return validateArrayAgainstField(child, &field.Children[0])
	case TypeStruct:
		if len(array.Children) != len(field.Children) {
			return fmt.Errorf("%w: struct child count mismatch", ErrInvalidData)
		}
		for i := range array.Children {
			child, err := array.Children[i].Slice(array.ValueOffset, array.Length)
			if err != nil {
				return err
			}
			if err := validateArrayAgainstField(child, &field.Children[i]); err != nil {
				return err
			}
		}
	}
	return nil
}

// DecodeRecordBatch decodes the flatbuffer RecordBatch and its body into
// logical arrays. A dictionary store is required for schemas containing
// dictionary-encoded fields, and every index is checked against the current
// dictionary table before the batch is returned.
func DecodeRecordBatch(schema Schema, rb RecordBatchMessage, body []byte, dictionaries *DictionaryStore) (*RecordBatch, error) {
	if err := validateSchema(schema); err != nil {
		return nil, err
	}
	if rb.Length < 0 || rb.Length > math.MaxInt32 {
		return nil, fmt.Errorf("%w: invalid batch length", ErrInvalidFrame)
	}

	cursor := decodeCursor{message: rb, body: body}
	batch := &RecordBatch{Length: int(rb.Length), Columns: make([]*Array, len(schema.Fields))}
	for i := range schema.Fields {
		array, err := cursor.decodeArray(schema.Fields[i], batch.Length, dictionaries)
		if err != nil {
			return nil, fmt.Errorf("column %d: %w", i, err)
		}
		batch.Columns[i] = array
	}
	if cursor.nodeIndex != len(rb.Nodes) {
		return nil, fmt.Errorf("%w: %d unused field nodes", ErrInvalidFrame, len(rb.Nodes)-cursor.nodeIndex)
	}
	if cursor.bufferIndex != len(rb.Buffers) {
		return nil, fmt.Errorf("%w: %d unused buffers", ErrInvalidFrame, len(rb.Buffers)-cursor.bufferIndex)
	}
	return batch, nil
}

type decodeCursor struct {
	message     RecordBatchMessage
	body        []byte
	nodeIndex   int
	bufferIndex int
}

func (c *decodeCursor) nextNode(expectedLength int) (FieldNode, error) {
	if c.nodeIndex >= len(c.message.Nodes) {
		return FieldNode{}, fmt.Errorf("%w: field node vector exhausted", ErrInvalidFrame)
	}
	node := c.message.Nodes[c.nodeIndex]
	c.nodeIndex++
	if node.Length < 0 || node.Length > math.MaxInt32 {
		return FieldNode{}, fmt.Errorf("%w: field node length out of range", ErrInvalidFrame)
	}
	if expectedLength >= 0 && int(node.Length) != expectedLength {
		return FieldNode{}, fmt.Errorf("%w: field node length %d != expected %d", ErrInvalidFrame, node.Length, expectedLength)
	}
	if node.NullCount < 0 || node.NullCount > node.Length {
		return FieldNode{}, fmt.Errorf("%w: field node null_count out of range", ErrInvalidFrame)
	}
	return node, nil
}

func (c *decodeCursor) nextBuffer() ([]byte, error) {
	if c.bufferIndex >= len(c.message.Buffers) {
		return nil, fmt.Errorf("%w: buffer vector exhausted", ErrInvalidFrame)
	}
	region := c.message.Buffers[c.bufferIndex]
	c.bufferIndex++
	return bufferBytes(c.body, region)
}

func (c *decodeCursor) decodeArray(field Field, expectedLength int, dictionaries *DictionaryStore) (*Array, error) {
	node, err := c.nextNode(expectedLength)
	if err != nil {
		return nil, err
	}
	length := int(node.Length)
	validityBuffer, err := c.nextBuffer()
	if err != nil {
		return nil, err
	}
	validity, err := decodeValidity(validityBuffer, length, int(node.NullCount))
	if err != nil {
		return nil, err
	}
	if !field.Nullable && node.NullCount != 0 {
		return nil, fmt.Errorf("%w: non-nullable field contains nulls", ErrInvalidFrame)
	}

	array := &Array{
		Type:      field.Type,
		Length:    length,
		NullCount: int(node.NullCount),
		Validity:  validity,
	}
	if field.Dictionary != nil {
		if dictionaries == nil {
			return nil, fmt.Errorf("%w: dictionary id %d requires a dictionary store", ErrDictionary, field.Dictionary.ID)
		}
		indexBuffer, err := c.nextBuffer()
		if err != nil {
			return nil, err
		}
		array.IsDictionary = true
		array.DictionaryID = field.Dictionary.ID
		array.IndexType = field.Dictionary.IndexType
		switch field.Dictionary.IndexType {
		case TypeInt32:
			required := length * 4
			if len(indexBuffer) != required {
				return nil, fmt.Errorf("%w: int32 dictionary index buffer length %d != %d", ErrInvalidFrame, len(indexBuffer), required)
			}
			array.Int32Values = make([]int32, length)
			for i := 0; i < length; i++ {
				array.Int32Values[i] = int32(binary.LittleEndian.Uint32(indexBuffer[i*4:]))
			}
		case TypeInt64:
			required := length * 8
			if len(indexBuffer) != required {
				return nil, fmt.Errorf("%w: int64 dictionary index buffer length %d != %d", ErrInvalidFrame, len(indexBuffer), required)
			}
			array.Int64Values = make([]int64, length)
			for i := 0; i < length; i++ {
				array.Int64Values[i] = int64(binary.LittleEndian.Uint64(indexBuffer[i*8:]))
			}
		default:
			return nil, fmt.Errorf("%w: unsupported dictionary index type", ErrInvalidFrame)
		}
		if err := dictionaries.validateIndices(array); err != nil {
			return nil, err
		}
		return array, nil
	}

	switch field.Type {
	case TypeInt32:
		buffer, err := c.nextBuffer()
		if err != nil {
			return nil, err
		}
		if len(buffer) != length*4 {
			return nil, fmt.Errorf("%w: int32 buffer length mismatch", ErrInvalidFrame)
		}
		array.Int32Values = make([]int32, length)
		for i := 0; i < length; i++ {
			array.Int32Values[i] = int32(binary.LittleEndian.Uint32(buffer[i*4:]))
		}
	case TypeInt64:
		buffer, err := c.nextBuffer()
		if err != nil {
			return nil, err
		}
		if len(buffer) != length*8 {
			return nil, fmt.Errorf("%w: int64 buffer length mismatch", ErrInvalidFrame)
		}
		array.Int64Values = make([]int64, length)
		for i := 0; i < length; i++ {
			array.Int64Values[i] = int64(binary.LittleEndian.Uint64(buffer[i*8:]))
		}
	case TypeFloat64:
		buffer, err := c.nextBuffer()
		if err != nil {
			return nil, err
		}
		if len(buffer) != length*8 {
			return nil, fmt.Errorf("%w: float64 buffer length mismatch", ErrInvalidFrame)
		}
		array.Float64Values = make([]float64, length)
		for i := 0; i < length; i++ {
			array.Float64Values[i] = math.Float64frombits(binary.LittleEndian.Uint64(buffer[i*8:]))
		}
	case TypeUtf8, TypeBinary:
		offsetsBuffer, err := c.nextBuffer()
		if err != nil {
			return nil, err
		}
		data, err := c.nextBuffer()
		if err != nil {
			return nil, err
		}
		offsets, err := decodeOffsets(offsetsBuffer, length, len(data))
		if err != nil {
			return nil, err
		}
		array.Offsets = offsets
		array.Data = data
		if field.Type == TypeUtf8 {
			for i := 0; i < length; i++ {
				if !array.IsValid(i) {
					continue
				}
				start := int(offsets[i])
				end := int(offsets[i+1])
				if !utf8.Valid(data[start:end]) {
					return nil, fmt.Errorf("%w: invalid UTF-8 at row %d", ErrInvalidFrame, i)
				}
			}
		}
	case TypeList:
		offsetsBuffer, err := c.nextBuffer()
		if err != nil {
			return nil, err
		}
		offsets, err := decodeOffsets(offsetsBuffer, length, math.MaxInt32)
		if err != nil {
			return nil, err
		}
		child, err := c.decodeArray(field.Children[0], -1, dictionaries)
		if err != nil {
			return nil, err
		}
		if len(offsets) > 0 && int(offsets[len(offsets)-1]) > child.Length {
			return nil, fmt.Errorf("%w: list offset exceeds child length", ErrInvalidFrame)
		}
		array.Offsets = offsets
		array.Children = []*Array{child}
	case TypeStruct:
		array.Children = make([]*Array, len(field.Children))
		for i := range field.Children {
			child, err := c.decodeArray(field.Children[i], length, dictionaries)
			if err != nil {
				return nil, err
			}
			array.Children[i] = child
		}
	default:
		return nil, fmt.Errorf("%w: unsupported field type %s", ErrInvalidFrame, field.Type)
	}
	if err := array.validateView(); err != nil {
		return nil, err
	}
	return array, nil
}

func decodeValidity(buffer []byte, length, nullCount int) ([]byte, error) {
	if nullCount == 0 {
		if len(buffer) == 0 {
			return nil, nil
		}
		if len(buffer) < (length+7)/8 {
			return nil, fmt.Errorf("%w: validity buffer too short", ErrInvalidFrame)
		}
		if countNulls(buffer, 0, length) != 0 {
			return nil, fmt.Errorf("%w: null_count is zero but validity has nulls", ErrInvalidFrame)
		}
		return buffer, nil
	}
	if len(buffer) < (length+7)/8 {
		return nil, fmt.Errorf("%w: validity buffer too short for nulls", ErrInvalidFrame)
	}
	if countNulls(buffer, 0, length) != nullCount {
		return nil, fmt.Errorf("%w: null_count does not match validity bitmap", ErrInvalidFrame)
	}
	return buffer, nil
}

func decodeOffsets(buffer []byte, length, dataLength int) ([]int32, error) {
	if length > (math.MaxInt-4)/4 || len(buffer) != (length+1)*4 {
		return nil, fmt.Errorf("%w: offset buffer length mismatch", ErrInvalidFrame)
	}
	offsets := make([]int32, length+1)
	previous := int64(0)
	for i := 0; i <= length; i++ {
		value := int32(binary.LittleEndian.Uint32(buffer[i*4:]))
		if value < 0 || int64(value) < previous || int64(value) > int64(dataLength) {
			return nil, fmt.Errorf("%w: invalid offset at %d", ErrInvalidFrame, i)
		}
		offsets[i] = value
		previous = int64(value)
	}
	return offsets, nil
}

// DecodeDictionaryBatch decodes a dictionary batch using the value field
// registered for its id in schema and applies it to store.
func DecodeDictionaryBatch(schema Schema, batch DictionaryBatchMessage, body []byte, store *DictionaryStore) error {
	if store == nil {
		return fmt.Errorf("%w: nil dictionary store", ErrDictionary)
	}
	if batch.Data.Length < 0 || batch.Data.Length > math.MaxInt32 {
		return fmt.Errorf("%w: invalid dictionary batch length", ErrInvalidFrame)
	}
	field, ok := dictionaryField(schema, batch.ID)
	if !ok {
		return fmt.Errorf("%w: dictionary id %d is not referenced by schema", ErrDictionary, batch.ID)
	}
	cursor := decodeCursor{message: batch.Data, body: body}
	values, err := cursor.decodeArray(field, int(batch.Data.Length), nil)
	if err != nil {
		return err
	}
	if cursor.nodeIndex != len(batch.Data.Nodes) || cursor.bufferIndex != len(batch.Data.Buffers) {
		return fmt.Errorf("%w: unused nodes or buffers in dictionary batch", ErrInvalidFrame)
	}
	return store.Apply(batch.ID, batch.IsDelta, values)
}
