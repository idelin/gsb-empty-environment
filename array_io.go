package arrowipc

import (
	"encoding/binary"
	"fmt"
	"math"
	"unicode/utf8"
)

type encodedArrays struct {
	nodes   []FieldNode
	buffers [][]byte
}

func encodeRecordBatch(schema Schema, batch RecordBatch) ([]byte, RecordBatchMessage, error) {
	if err := validateSchema(schema); err != nil {
		return nil, RecordBatchMessage{}, err
	}
	if batch.Length < 0 {
		return nil, RecordBatchMessage{}, fmt.Errorf("%w: negative record batch length", ErrInvalidData)
	}
	if len(batch.Columns) != len(schema.Fields) {
		return nil, RecordBatchMessage{}, fmt.Errorf("%w: %d columns for %d fields", ErrInvalidData, len(batch.Columns), len(schema.Fields))
	}

	encoded := &encodedArrays{}
	for i := range batch.Columns {
		if batch.Columns[i] == nil {
			return nil, RecordBatchMessage{}, fmt.Errorf("%w: nil column %d", ErrInvalidData, i)
		}
		if batch.Columns[i].Length != batch.Length {
			return nil, RecordBatchMessage{}, fmt.Errorf("%w: column %d length %d != batch length %d",
				ErrInvalidData, i, batch.Columns[i].Length, batch.Length)
		}
		if err := encodeArrayWithField(encoded, batch.Columns[i], &schema.Fields[i]); err != nil {
			return nil, RecordBatchMessage{}, fmt.Errorf("column %d: %w", i, err)
		}
	}
	body, buffers, err := packBody(encoded.buffers)
	if err != nil {
		return nil, RecordBatchMessage{}, err
	}
	return body, RecordBatchMessage{
		Length:  int64(batch.Length),
		Nodes:   encoded.nodes,
		Buffers: buffers,
	}, nil
}

func encodeDictionaryPool(values *Array) ([]byte, RecordBatchMessage, error) {
	if values == nil {
		return nil, RecordBatchMessage{}, fmt.Errorf("%w: nil dictionary values", ErrInvalidData)
	}
	if values.IsDictionary {
		return nil, RecordBatchMessage{}, fmt.Errorf("%w: dictionary values cannot themselves be encoded indices", ErrInvalidData)
	}
	field := fieldFromArray(values)
	encoded := &encodedArrays{}
	if err := encodeArrayWithField(encoded, values, &field); err != nil {
		return nil, RecordBatchMessage{}, err
	}
	body, buffers, err := packBody(encoded.buffers)
	if err != nil {
		return nil, RecordBatchMessage{}, err
	}
	return body, RecordBatchMessage{
		Length:  int64(values.Length),
		Nodes:   encoded.nodes,
		Buffers: buffers,
	}, nil
}

func fieldFromArray(a *Array) Field {
	field := Field{Nullable: true, Type: a.Type}
	if a.IsDictionary {
		field.Type = a.Type
	}
	field.Children = make([]Field, len(a.Children))
	for i, child := range a.Children {
		field.Children[i] = fieldFromArray(child)
	}
	return field
}

func encodeArrayWithField(out *encodedArrays, array *Array, field *Field) error {
	if array == nil {
		return fmt.Errorf("%w: nil array", ErrInvalidData)
	}
	if err := array.validateView(); err != nil {
		return err
	}
	actualNulls := countNulls(array.Validity, array.ValidityOffset, array.Length)
	if actualNulls != array.NullCount {
		return fmt.Errorf("%w: null_count %d does not match bitmap (%d)", ErrInvalidData, array.NullCount, actualNulls)
	}

	isDictionary := array.IsDictionary
	indexType := array.IndexType
	if field != nil {
		if field.Type != array.Type {
			return fmt.Errorf("%w: array type %s does not match field type %s", ErrInvalidData, array.Type, field.Type)
		}
		if !field.Nullable && array.NullCount != 0 {
			return fmt.Errorf("%w: non-nullable field has nulls", ErrInvalidData)
		}
		if field.Dictionary != nil {
			if !array.IsDictionary {
				return fmt.Errorf("%w: field is dictionary-encoded but array is not", ErrInvalidData)
			}
			if array.DictionaryID != field.Dictionary.ID {
				return fmt.Errorf("%w: dictionary id %d does not match field id %d",
					ErrInvalidData, array.DictionaryID, field.Dictionary.ID)
			}
			if array.IndexType != field.Dictionary.IndexType {
				return fmt.Errorf("%w: dictionary index type %s does not match field type %s",
					ErrInvalidData, array.IndexType, field.Dictionary.IndexType)
			}
			indexType = field.Dictionary.IndexType
		} else if array.IsDictionary {
			return fmt.Errorf("%w: array is dictionary-encoded but field is not", ErrInvalidData)
		}
	}

	out.nodes = append(out.nodes, FieldNode{Length: int64(array.Length), NullCount: int64(array.NullCount)})
	validity, err := packValidity(array.Validity, array.ValidityOffset, array.Length, array.NullCount)
	if err != nil {
		return err
	}
	out.buffers = append(out.buffers, validity)

	if isDictionary {
		var indices []byte
		switch indexType {
		case TypeInt32:
			if array.ValueOffset+array.Length > len(array.Int32Values) {
				return fmt.Errorf("%w: dictionary int32 index buffer too short", ErrInvalidData)
			}
			indices = make([]byte, array.Length*4)
			for i := 0; i < array.Length; i++ {
				writeInt32(indices[i*4:], array.Int32Values[array.ValueOffset+i])
			}
		case TypeInt64:
			if array.ValueOffset+array.Length > len(array.Int64Values) {
				return fmt.Errorf("%w: dictionary int64 index buffer too short", ErrInvalidData)
			}
			indices = make([]byte, array.Length*8)
			for i := 0; i < array.Length; i++ {
				binary.LittleEndian.PutUint64(indices[i*8:], uint64(array.Int64Values[array.ValueOffset+i]))
			}
		default:
			return fmt.Errorf("%w: unsupported dictionary index type %s", ErrInvalidData, indexType)
		}
		out.buffers = append(out.buffers, indices)
		return nil
	}

	switch array.Type {
	case TypeInt32:
		values := make([]byte, array.Length*4)
		for i := 0; i < array.Length; i++ {
			writeInt32(values[i*4:], array.Int32Values[array.ValueOffset+i])
		}
		out.buffers = append(out.buffers, values)
	case TypeInt64:
		values := make([]byte, array.Length*8)
		for i := 0; i < array.Length; i++ {
			binary.LittleEndian.PutUint64(values[i*8:], uint64(array.Int64Values[array.ValueOffset+i]))
		}
		out.buffers = append(out.buffers, values)
	case TypeFloat64:
		values := make([]byte, array.Length*8)
		for i := 0; i < array.Length; i++ {
			binary.LittleEndian.PutUint64(values[i*8:], math.Float64bits(array.Float64Values[array.ValueOffset+i]))
		}
		out.buffers = append(out.buffers, values)
	case TypeUtf8, TypeBinary:
		logicalOffsets, data, err := encodeBinaryView(array)
		if err != nil {
			return err
		}
		if array.Type == TypeUtf8 {
			for i := 0; i < array.Length; i++ {
				if !array.IsValid(i) {
					continue
				}
				start, end := int(logicalOffsets[i]), int(logicalOffsets[i+1])
				if !utf8.Valid(data[start:end]) {
					return fmt.Errorf("%w: invalid UTF-8 at row %d", ErrInvalidData, i)
				}
			}
		}
		offsets := make([]byte, len(logicalOffsets)*4)
		for i, value := range logicalOffsets {
			writeInt32(offsets[i*4:], value)
		}
		out.buffers = append(out.buffers, offsets, data)
	case TypeList:
		if len(array.Children) != 1 || array.Children[0] == nil {
			return fmt.Errorf("%w: list requires exactly one child", ErrInvalidData)
		}
		start := int(array.Offsets[array.ValueOffset])
		end := int(array.Offsets[array.ValueOffset+array.Length])
		offsets := make([]byte, (array.Length+1)*4)
		for i := 0; i <= array.Length; i++ {
			value := int64(array.Offsets[array.ValueOffset+i]) - int64(start)
			if value < 0 || value > math.MaxInt32 {
				return fmt.Errorf("%w: list offset outside int32", ErrInvalidData)
			}
			writeInt32(offsets[i*4:], int32(value))
		}
		out.buffers = append(out.buffers, offsets)
		childSlice, err := array.Children[0].Slice(start, end-start)
		if err != nil {
			return fmt.Errorf("%w: invalid list child range: %v", ErrInvalidData, err)
		}
		var childField *Field
		if field != nil {
			childField = &field.Children[0]
		}
		if err := encodeArrayWithField(out, childSlice, childField); err != nil {
			return err
		}
	case TypeStruct:
		var fields []Field
		if field != nil {
			fields = field.Children
			if len(fields) != len(array.Children) {
				return fmt.Errorf("%w: struct child count mismatch", ErrInvalidData)
			}
		}
		for i, child := range array.Children {
			childSlice, err := child.Slice(array.ValueOffset, array.Length)
			if err != nil {
				return fmt.Errorf("%w: invalid struct child %d: %v", ErrInvalidData, i, err)
			}
			var childField *Field
			if len(fields) > 0 {
				childField = &fields[i]
			}
			if err := encodeArrayWithField(out, childSlice, childField); err != nil {
				return err
			}
		}
	default:
		return fmt.Errorf("%w: unsupported array type %s", ErrInvalidData, array.Type)
	}
	return nil
}

func encodeBinaryView(array *Array) ([]int32, []byte, error) {
	start := int(array.Offsets[array.ValueOffset])
	end := int(array.Offsets[array.ValueOffset+array.Length])
	offsets := make([]int32, array.Length+1)
	previous := int64(0)
	for i := 0; i <= array.Length; i++ {
		value := int64(array.Offsets[array.ValueOffset+i]) - int64(start)
		if value < 0 || value < previous || value > math.MaxInt32 {
			return nil, nil, fmt.Errorf("%w: invalid rebased binary offset", ErrInvalidData)
		}
		offsets[i] = int32(value)
		previous = value
	}
	return offsets, array.Data[start:end], nil
}

func packValidity(bitmap []byte, bitOffset, length, nullCount int) ([]byte, error) {
	if nullCount == 0 {
		return nil, nil
	}
	if length == 0 {
		return nil, nil
	}
	if bitmap == nil || bitOffset < 0 || bitOffset+length > len(bitmap)*8 {
		return nil, fmt.Errorf("%w: validity bitmap too short for null_count", ErrInvalidData)
	}
	packed := make([]byte, (length+7)/8)
	for i := 0; i < length; i++ {
		if bitmap[(bitOffset+i)/8]&(1<<uint((bitOffset+i)%8)) != 0 {
			packed[i/8] |= 1 << uint(i%8)
		}
	}
	return packed, nil
}

func packBody(data [][]byte) ([]byte, []BufferRegion, error) {
	regions := make([]BufferRegion, len(data))
	offset := 0
	var body []byte
	for i, buffer := range data {
		aligned := alignTo(offset, 64)
		if aligned > offset {
			body = append(body, make([]byte, aligned-offset)...)
		}
		if aligned > math.MaxInt64-len(buffer) {
			return nil, nil, fmt.Errorf("%w: message body overflow", ErrInvalidData)
		}
		regions[i] = BufferRegion{Offset: int64(aligned), Length: int64(len(buffer))}
		body = append(body, buffer...)
		offset = aligned + len(buffer)
	}
	padded := alignTo(len(body), 64)
	if padded > len(body) {
		body = append(body, make([]byte, padded-len(body))...)
	}
	return body, regions, nil
}
