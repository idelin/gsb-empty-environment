// Package arrowipc implements the Apache Arrow IPC stream format without any
// third-party dependencies.
//
// The package deliberately exposes the Arrow buffer layout instead of hiding
// it behind an expression engine. Arrays keep their validity bitmap bit offset
// and value offset, so slicing and re-encoding does not require a full copy
// until the IPC body is assembled.
package arrowipc

import (
	"fmt"
)

// DataType is the subset of Arrow logical types implemented by this package.
// Nested type shape is carried by Field.Children.
type DataType uint8

const (
	TypeInt32 DataType = iota + 1
	TypeInt64
	TypeFloat64
	TypeUtf8
	TypeBinary
	TypeList
	TypeStruct
)

func (t DataType) String() string {
	switch t {
	case TypeInt32:
		return "int32"
	case TypeInt64:
		return "int64"
	case TypeFloat64:
		return "float64"
	case TypeUtf8:
		return "utf8"
	case TypeBinary:
		return "binary"
	case TypeList:
		return "list"
	case TypeStruct:
		return "struct"
	default:
		return fmt.Sprintf("DataType(%d)", uint8(t))
	}
}

func (t DataType) valid() bool {
	return t >= TypeInt32 && t <= TypeStruct
}

// Field describes one Arrow field. A dictionary-encoded field keeps its value
// type in Type/Children and its index metadata in Dictionary.
type Field struct {
	Name       string
	Nullable   bool
	Type       DataType
	Children   []Field
	Dictionary *DictionaryEncoding
}

// DictionaryEncoding is Arrow's DictionaryEncoding table.
type DictionaryEncoding struct {
	ID        int64
	IndexType DataType
	IsOrdered bool
}

// Schema is an Arrow IPC schema. Only little-endian schemas are accepted.
type Schema struct {
	Fields []Field
}

// Array is a logical view over Arrow buffers.
//
// Length is the number of logical rows. ValidityOffset is the bit position of
// logical row zero in Validity. ValueOffset is the logical row offset into the
// typed values, Offsets and Data backing stores. Slicing only adjusts Length,
// ValidityOffset and ValueOffset; buffer contents are shared.
//
// A dictionary-encoded array stores its indices in Int32Values or
// Int64Values according to IndexType. IsDictionary distinguishes that storage
// from a regular value array. DictionaryID identifies the dictionary batch.
type Array struct {
	Type DataType

	Length    int
	NullCount int

	Validity       []byte
	ValidityOffset int

	ValueOffset int

	Int32Values   []int32
	Int64Values   []int64
	Float64Values []float64

	// Offsets are used by Utf8, Binary and List. For Utf8/Binary they index
	// Data; for List they index Children[0]. The logical array uses
	// Offsets[ValueOffset : ValueOffset+Length+1].
	Offsets []int32
	Data    []byte

	// Children contains one child for List and one child per field for Struct.
	// Children are backing arrays; serialization slices the relevant range.
	Children []*Array

	IsDictionary bool
	DictionaryID int64
	IndexType    DataType
}

// NewInt32Array creates an Int32 array. validity is LSB-first and starts at
// logical row zero. A nullCount of -1 means "compute from validity"; with a
// nil validity bitmap the computed count is zero.
func NewInt32Array(values []int32, validity []byte, nullCount int) *Array {
	return &Array{
		Type:        TypeInt32,
		Length:      len(values),
		NullCount:   normalizeNullCount(len(values), validity, 0, nullCount),
		Validity:    validity,
		Int32Values: values,
	}
}

// NewInt64Array creates an Int64 array.
func NewInt64Array(values []int64, validity []byte, nullCount int) *Array {
	return &Array{
		Type:        TypeInt64,
		Length:      len(values),
		NullCount:   normalizeNullCount(len(values), validity, 0, nullCount),
		Validity:    validity,
		Int64Values: values,
	}
}

// NewFloat64Array creates a Float64 array.
func NewFloat64Array(values []float64, validity []byte, nullCount int) *Array {
	return &Array{
		Type:          TypeFloat64,
		Length:        len(values),
		NullCount:     normalizeNullCount(len(values), validity, 0, nullCount),
		Validity:      validity,
		Float64Values: values,
	}
}

// NewUtf8Array creates a Utf8 array from Arrow offsets and character data.
func NewUtf8Array(offsets []int32, data []byte, validity []byte, nullCount int) *Array {
	length := 0
	if len(offsets) > 0 {
		length = len(offsets) - 1
	}
	return &Array{
		Type:      TypeUtf8,
		Length:    length,
		NullCount: normalizeNullCount(length, validity, 0, nullCount),
		Validity:  validity,
		Offsets:   offsets,
		Data:      data,
	}
}

// NewUtf8Strings builds a Utf8 array. Null entries still occupy one offset
// slot but contribute no character bytes.
func NewUtf8Strings(values []string, validity []byte, nullCount int) *Array {
	offsets := make([]int32, len(values)+1)
	var data []byte
	for i, value := range values {
		offsets[i] = int32(len(data))
		if !isValidBit(validity, 0, i) {
			continue
		}
		data = append(data, value...)
	}
	offsets[len(values)] = int32(len(data))
	return NewUtf8Array(offsets, data, validity, nullCount)
}

// NewBinaryArray creates a Binary array from Arrow offsets and data.
func NewBinaryArray(offsets []int32, data []byte, validity []byte, nullCount int) *Array {
	length := 0
	if len(offsets) > 0 {
		length = len(offsets) - 1
	}
	return &Array{
		Type:      TypeBinary,
		Length:    length,
		NullCount: normalizeNullCount(length, validity, 0, nullCount),
		Validity:  validity,
		Offsets:   offsets,
		Data:      data,
	}
}

// NewBinarySlices builds a Binary array from individual byte slices.
func NewBinarySlices(values [][]byte, validity []byte, nullCount int) *Array {
	offsets := make([]int32, len(values)+1)
	var data []byte
	for i, value := range values {
		offsets[i] = int32(len(data))
		if !isValidBit(validity, 0, i) {
			continue
		}
		data = append(data, value...)
	}
	offsets[len(values)] = int32(len(data))
	return NewBinaryArray(offsets, data, validity, nullCount)
}

// NewListArray creates a List array. offsets has Length+1 entries and indexes
// child. child is expected to be a backing array for the complete offset range.
func NewListArray(offsets []int32, child *Array, validity []byte, nullCount int) *Array {
	length := 0
	if len(offsets) > 0 {
		length = len(offsets) - 1
	}
	return &Array{
		Type:      TypeList,
		Length:    length,
		NullCount: normalizeNullCount(length, validity, 0, nullCount),
		Validity:  validity,
		Offsets:   offsets,
		Children:  []*Array{child},
	}
}

// NewStructArray creates a Struct array. Every child has the same number of
// logical rows as the struct.
func NewStructArray(children []*Array, validity []byte, nullCount int) *Array {
	length := 0
	if len(children) > 0 {
		length = children[0].Length
	}
	return &Array{
		Type:      TypeStruct,
		Length:    length,
		NullCount: normalizeNullCount(length, validity, 0, nullCount),
		Validity:  validity,
		Children:  children,
	}
}

// NewDictionaryArray creates an array of Int32 dictionary indices. valueType
// is the logical type of the dictionary values.
func NewDictionaryArray(dictionaryID int64, valueType, indexType DataType, indices []int32, validity []byte, nullCount int) *Array {
	return &Array{
		Type:         valueType,
		Length:       len(indices),
		NullCount:    normalizeNullCount(len(indices), validity, 0, nullCount),
		Validity:     validity,
		Int32Values:  indices,
		IsDictionary: true,
		DictionaryID: dictionaryID,
		IndexType:    indexType,
	}
}

// NewDictionaryInt64Array creates a dictionary index array with Int64 indices.
func NewDictionaryInt64Array(dictionaryID int64, valueType DataType, indices []int64, validity []byte, nullCount int) *Array {
	return &Array{
		Type:         valueType,
		Length:       len(indices),
		NullCount:    normalizeNullCount(len(indices), validity, 0, nullCount),
		Validity:     validity,
		Int64Values:  indices,
		IsDictionary: true,
		DictionaryID: dictionaryID,
		IndexType:    TypeInt64,
	}
}

func normalizeNullCount(length int, validity []byte, bitOffset, nullCount int) int {
	if nullCount >= 0 {
		return nullCount
	}
	return countNulls(validity, bitOffset, length)
}

// IsValid reports whether logical row i is valid. i is relative to this
// array's logical view, not to the backing buffers.
func (a *Array) IsValid(i int) bool {
	if a == nil || i < 0 || i >= a.Length {
		return false
	}
	return isValidBit(a.Validity, a.ValidityOffset, i)
}

// Slice returns a zero-copy logical view of [offset, offset+length).
func (a *Array) Slice(offset, length int) (*Array, error) {
	if a == nil {
		return nil, fmt.Errorf("%w: nil array", ErrInvalidData)
	}
	if offset < 0 || length < 0 || offset > a.Length || length > a.Length-offset {
		return nil, fmt.Errorf("%w: slice [%d,%d) outside array length %d", ErrInvalidData, offset, offset+length, a.Length)
	}
	if length == 0 {
		// Still validate the backing view so an invalid array cannot silently
		// become valid by taking an empty slice.
		if err := a.validateView(); err != nil {
			return nil, err
		}
	}

	out := *a
	out.Length = length
	out.ValidityOffset += offset
	out.ValueOffset += offset
	out.NullCount = countNulls(a.Validity, a.ValidityOffset+offset, length)
	out.Int32Values = a.Int32Values
	out.Int64Values = a.Int64Values
	out.Float64Values = a.Float64Values
	out.Offsets = a.Offsets
	out.Data = a.Data
	out.Children = a.Children
	return &out, nil
}

func (a *Array) validateView() error {
	if a == nil {
		return fmt.Errorf("%w: nil array", ErrInvalidData)
	}
	if !a.Type.valid() {
		return fmt.Errorf("%w: unknown type %d", ErrInvalidData, uint8(a.Type))
	}
	if a.Length < 0 || a.NullCount < 0 || a.NullCount > a.Length {
		return fmt.Errorf("%w: invalid length/null_count %d/%d", ErrInvalidData, a.Length, a.NullCount)
	}
	if a.ValidityOffset < 0 || a.ValueOffset < 0 {
		return fmt.Errorf("%w: negative buffer offset", ErrInvalidData)
	}
	if a.Validity != nil && a.ValidityOffset+a.Length > len(a.Validity)*8 {
		return fmt.Errorf("%w: validity range exceeds bitmap", ErrInvalidData)
	}
	if a.IsDictionary {
		switch a.IndexType {
		case TypeInt32:
			if a.ValueOffset+a.Length > len(a.Int32Values) {
				return fmt.Errorf("%w: dictionary index buffer too short", ErrInvalidData)
			}
		case TypeInt64:
			if a.ValueOffset+a.Length > len(a.Int64Values) {
				return fmt.Errorf("%w: dictionary index buffer too short", ErrInvalidData)
			}
		default:
			return fmt.Errorf("%w: unsupported dictionary index type %s", ErrInvalidData, a.IndexType)
		}
		return nil
	}

	switch a.Type {
	case TypeInt32:
		if a.ValueOffset+a.Length > len(a.Int32Values) {
			return fmt.Errorf("%w: int32 values too short", ErrInvalidData)
		}
	case TypeInt64:
		if a.ValueOffset+a.Length > len(a.Int64Values) {
			return fmt.Errorf("%w: int64 values too short", ErrInvalidData)
		}
	case TypeFloat64:
		if a.ValueOffset+a.Length > len(a.Float64Values) {
			return fmt.Errorf("%w: float64 values too short", ErrInvalidData)
		}
	case TypeUtf8, TypeBinary:
		if a.ValueOffset+a.Length+1 > len(a.Offsets) {
			return fmt.Errorf("%w: offsets too short", ErrInvalidData)
		}
		base := a.Offsets[a.ValueOffset]
		if base < 0 || int(base) > len(a.Data) {
			return fmt.Errorf("%w: first offset out of range", ErrInvalidData)
		}
		previous := base
		for i := 1; i <= a.Length; i++ {
			value := a.Offsets[a.ValueOffset+i]
			if value < previous || int(value) > len(a.Data) {
				return fmt.Errorf("%w: non-monotonic or out-of-range offset", ErrInvalidData)
			}
			previous = value
		}
	case TypeList:
		if a.ValueOffset+a.Length+1 > len(a.Offsets) {
			return fmt.Errorf("%w: list offsets too short", ErrInvalidData)
		}
		if len(a.Children) != 1 || a.Children[0] == nil {
			return fmt.Errorf("%w: list requires exactly one child", ErrInvalidData)
		}
		base := a.Offsets[a.ValueOffset]
		if base < 0 || int(base) > a.Children[0].Length {
			return fmt.Errorf("%w: list child offset out of range", ErrInvalidData)
		}
		previous := base
		for i := 1; i <= a.Length; i++ {
			value := a.Offsets[a.ValueOffset+i]
			if value < previous || int(value) > a.Children[0].Length {
				return fmt.Errorf("%w: list offset out of range", ErrInvalidData)
			}
			previous = value
		}
	case TypeStruct:
		for _, child := range a.Children {
			if child == nil || a.ValueOffset+a.Length > child.Length {
				return fmt.Errorf("%w: struct child too short", ErrInvalidData)
			}
		}
	}
	return nil
}

func isValidBit(bitmap []byte, bitOffset, index int) bool {
	bit := bitOffset + index
	if bit < 0 || bit >= len(bitmap)*8 {
		return true
	}
	return bitmap[bit/8]&(1<<uint(bit%8)) != 0
}

func countNulls(bitmap []byte, bitOffset, length int) int {
	if bitmap == nil || length == 0 {
		return 0
	}
	nulls := 0
	for i := 0; i < length; i++ {
		if !isValidBit(bitmap, bitOffset, i) {
			nulls++
		}
	}
	return nulls
}
