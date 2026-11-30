package arrowipc

import (
	"fmt"
	"math"
	"sync"
)

// DictionaryStore owns the current dictionary value arrays keyed by dictionary
// id. Apply performs an atomic pointer swap for replacements and builds a new
// concatenated array for deltas, so readers never observe a partially updated
// dictionary.
type DictionaryStore struct {
	mu     sync.RWMutex
	values map[int64]*Array
	types  map[int64]Field
}

// NewDictionaryStore returns an empty dictionary store.
func NewDictionaryStore() *DictionaryStore {
	return &DictionaryStore{
		values: make(map[int64]*Array),
		types:  make(map[int64]Field),
	}
}

// RegisterSchema records the value type used by each dictionary id.
func (s *DictionaryStore) RegisterSchema(schema Schema) error {
	if err := validateSchema(schema); err != nil {
		return err
	}
	if s == nil {
		return fmt.Errorf("%w: nil dictionary store", ErrDictionary)
	}
	var walk func(Field) error
	walk = func(field Field) error {
		if field.Dictionary != nil {
			valueField := field
			valueField.Name = ""
			valueField.Nullable = true
			valueField.Dictionary = nil
			if err := s.registerField(field.Dictionary.ID, valueField); err != nil {
				return err
			}
		}
		for i := range field.Children {
			if err := walk(field.Children[i]); err != nil {
				return err
			}
		}
		return nil
	}
	for i := range schema.Fields {
		if err := walk(schema.Fields[i]); err != nil {
			return err
		}
	}
	return nil
}

func (s *DictionaryStore) registerField(id int64, field Field) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if previous, ok := s.types[id]; ok {
		if !sameValueShape(previous, field) {
			return fmt.Errorf("%w: dictionary id %d registered with conflicting types", ErrDictionary, id)
		}
		return nil
	}
	s.types[id] = field
	return nil
}

// Apply installs or extends one dictionary. isDelta=false atomically replaces
// the dictionary; isDelta=true appends values while preserving all old indices.
func (s *DictionaryStore) Apply(id int64, isDelta bool, values *Array) error {
	if s == nil {
		return fmt.Errorf("%w: nil dictionary store", ErrDictionary)
	}
	if values == nil {
		return fmt.Errorf("%w: nil dictionary values", ErrDictionary)
	}
	if values.IsDictionary {
		return fmt.Errorf("%w: dictionary values cannot be dictionary indices", ErrDictionary)
	}
	if err := values.validateView(); err != nil {
		return err
	}
	if countNulls(values.Validity, values.ValidityOffset, values.Length) != values.NullCount {
		return fmt.Errorf("%w: dictionary null_count does not match bitmap", ErrDictionary)
	}
	incoming := fieldFromArray(values)

	s.mu.Lock()
	defer s.mu.Unlock()
	if expected, ok := s.types[id]; ok && !sameValueShape(expected, incoming) {
		return fmt.Errorf("%w: dictionary id %d value type mismatch", ErrDictionary, id)
	}
	old, exists := s.values[id]
	if isDelta && !exists {
		return fmt.Errorf("%w: delta for missing dictionary id %d", ErrDictionary, id)
	}
	if exists && !sameValueShape(fieldFromArray(old), incoming) {
		return fmt.Errorf("%w: dictionary id %d value type changed", ErrDictionary, id)
	}

	if isDelta {
		combined, err := concatArrays(old, values)
		if err != nil {
			return err
		}
		s.values[id] = combined
		return nil
	}
	replacement, err := cloneArray(values)
	if err != nil {
		return err
	}
	s.values[id] = replacement
	if _, ok := s.types[id]; !ok {
		s.types[id] = cloneFieldShape(incoming)
	}
	return nil
}

// Lookup returns a defensive copy of the current dictionary values.
func (s *DictionaryStore) Lookup(id int64) (*Array, bool) {
	if s == nil {
		return nil, false
	}
	s.mu.RLock()
	value, ok := s.values[id]
	s.mu.RUnlock()
	if !ok {
		return nil, false
	}
	clone, err := cloneArray(value)
	if err != nil {
		return nil, false
	}
	return clone, true
}

// Len reports the current value count for a dictionary id.
func (s *DictionaryStore) Len(id int64) (int, bool) {
	if s == nil {
		return 0, false
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	value, ok := s.values[id]
	if !ok {
		return 0, false
	}
	return value.Length, true
}

func (s *DictionaryStore) validateIndices(array *Array) error {
	_, err := s.dictionaryForIndices(array)
	return err
}

// dictionaryForIndices returns an immutable dictionary snapshot after
// validating all non-null indices against it. The snapshot is obtained under
// one read lock so a concurrent replacement cannot create a validate/use race.
func (s *DictionaryStore) dictionaryForIndices(array *Array) (*Array, error) {
	if s == nil {
		return nil, fmt.Errorf("%w: nil dictionary store", ErrDictionary)
	}
	if array == nil || !array.IsDictionary {
		return nil, fmt.Errorf("%w: not a dictionary index array", ErrDictionary)
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	dictionary, ok := s.values[array.DictionaryID]
	if !ok {
		return nil, fmt.Errorf("%w: missing dictionary id %d", ErrDictionary, array.DictionaryID)
	}
	if dictionary.Type != array.Type {
		return nil, fmt.Errorf("%w: dictionary id %d value type mismatch", ErrDictionary, array.DictionaryID)
	}
	if expected, registered := s.types[array.DictionaryID]; registered &&
		!sameValueShape(expected, fieldFromArray(dictionary)) {
		return nil, fmt.Errorf("%w: dictionary id %d registered value type mismatch", ErrDictionary, array.DictionaryID)
	}
	if err := array.validateView(); err != nil {
		return nil, err
	}
	for i := 0; i < array.Length; i++ {
		if !array.IsValid(i) {
			continue
		}
		index, err := arrayIndex(array, i)
		if err != nil {
			return nil, err
		}
		if index < 0 || index >= int64(dictionary.Length) {
			return nil, fmt.Errorf("%w: dictionary id %d index %d out of range [0,%d)",
				ErrDictionary, array.DictionaryID, index, dictionary.Length)
		}
	}
	return dictionary, nil
}

// ValidateDictionaries checks every dictionary index in the batch against the
// current dictionary table.
func (b RecordBatch) ValidateDictionaries(store *DictionaryStore) error {
	if store == nil {
		return fmt.Errorf("%w: nil dictionary store", ErrDictionary)
	}
	for i, column := range b.Columns {
		if err := validateDictionaryTree(column, store); err != nil {
			return fmt.Errorf("column %d: %w", i, err)
		}
	}
	return nil
}

func validateDictionaryTree(array *Array, store *DictionaryStore) error {
	if array == nil {
		return fmt.Errorf("%w: nil array", ErrInvalidData)
	}
	if array.IsDictionary {
		return store.validateIndices(array)
	}
	for i, child := range array.Children {
		if err := validateDictionaryTree(child, store); err != nil {
			return fmt.Errorf("child %d: %w", i, err)
		}
	}
	return nil
}

func arrayIndex(array *Array, logical int) (int64, error) {
	index := array.ValueOffset + logical
	switch array.IndexType {
	case TypeInt32:
		if index < 0 || index >= len(array.Int32Values) {
			return 0, fmt.Errorf("%w: dictionary int32 index out of bounds", ErrDictionary)
		}
		return int64(array.Int32Values[index]), nil
	case TypeInt64:
		if index < 0 || index >= len(array.Int64Values) {
			return 0, fmt.Errorf("%w: dictionary int64 index out of bounds", ErrDictionary)
		}
		return array.Int64Values[index], nil
	default:
		return 0, fmt.Errorf("%w: unsupported dictionary index type", ErrDictionary)
	}
}

// Materialize restores dictionary-encoded values in this array. Non-dictionary
// nested arrays are traversed as well.
func (a *Array) Materialize(store *DictionaryStore) (*Array, error) {
	if a == nil {
		return nil, fmt.Errorf("%w: nil array", ErrInvalidData)
	}
	if a.IsDictionary {
		if store == nil {
			return nil, fmt.Errorf("%w: nil dictionary store", ErrDictionary)
		}
		values, err := store.dictionaryForIndices(a)
		if err != nil {
			return nil, err
		}
		indices := make([]int64, a.Length)
		valid := make([]bool, a.Length)
		for i := 0; i < a.Length; i++ {
			valid[i] = a.IsValid(i)
			if valid[i] {
				index, err := arrayIndex(a, i)
				if err != nil {
					return nil, err
				}
				indices[i] = index
			}
		}
		return gatherArray(values, indices, valid)
	}

	clone, err := cloneArray(a)
	if err != nil {
		return nil, err
	}
	for i := range clone.Children {
		materialized, err := clone.Children[i].Materialize(store)
		if err != nil {
			return nil, err
		}
		if materialized.Length != clone.Children[i].Length {
			return nil, fmt.Errorf("%w: materialized child length changed", ErrInvalidData)
		}
		clone.Children[i] = materialized
	}
	return clone, nil
}

// Materialize restores dictionary-encoded columns.
func (b RecordBatch) Materialize(store *DictionaryStore) (*RecordBatch, error) {
	result := &RecordBatch{Length: b.Length, Columns: make([]*Array, len(b.Columns))}
	for i, column := range b.Columns {
		materialized, err := column.Materialize(store)
		if err != nil {
			return nil, fmt.Errorf("column %d: %w", i, err)
		}
		result.Columns[i] = materialized
	}
	return result, nil
}

func gatherArray(source *Array, indices []int64, valid []bool) (*Array, error) {
	if source == nil || len(indices) != len(valid) {
		return nil, fmt.Errorf("%w: invalid gather arguments", ErrInvalidData)
	}
	if err := source.validateView(); err != nil {
		return nil, err
	}
	if source.IsDictionary {
		return nil, fmt.Errorf("%w: nested dictionary values are not materializable", ErrDictionary)
	}
	effectiveValid := make([]bool, len(valid))
	for i, ok := range valid {
		if !ok {
			continue
		}
		if indices[i] < 0 || int(indices[i]) >= source.Length {
			return nil, fmt.Errorf("%w: gather index out of range", ErrInvalidData)
		}
		effectiveValid[i] = source.IsValid(int(indices[i]))
	}
	out := &Array{
		Type:     source.Type,
		Length:   len(indices),
		Children: make([]*Array, len(source.Children)),
	}
	for i := range effectiveValid {
		if !effectiveValid[i] {
			out.NullCount++
		}
	}
	if out.NullCount > 0 {
		out.Validity = make([]byte, (out.Length+7)/8)
		for i, ok := range effectiveValid {
			if ok {
				out.Validity[i/8] |= 1 << uint(i%8)
			}
		}
	}

	switch source.Type {
	case TypeInt32:
		out.Int32Values = make([]int32, len(indices))
		for i, index := range indices {
			if effectiveValid[i] {
				position := source.ValueOffset + int(index)
				out.Int32Values[i] = source.Int32Values[position]
			}
		}
	case TypeInt64:
		out.Int64Values = make([]int64, len(indices))
		for i, index := range indices {
			if effectiveValid[i] {
				position := source.ValueOffset + int(index)
				out.Int64Values[i] = source.Int64Values[position]
			}
		}
	case TypeFloat64:
		out.Float64Values = make([]float64, len(indices))
		for i, index := range indices {
			if effectiveValid[i] {
				position := source.ValueOffset + int(index)
				out.Float64Values[i] = source.Float64Values[position]
			}
		}
	case TypeUtf8, TypeBinary:
		out.Offsets = make([]int32, len(indices)+1)
		var data []byte
		for i, index := range indices {
			if len(data) > math.MaxInt32 {
				return nil, fmt.Errorf("%w: gathered binary data exceeds int32 offsets", ErrInvalidData)
			}
			out.Offsets[i] = int32(len(data))
			if !effectiveValid[i] {
				continue
			}
			start := int(source.Offsets[source.ValueOffset+int(index)])
			end := int(source.Offsets[source.ValueOffset+int(index)+1])
			data = append(data, source.Data[start:end]...)
		}
		out.Offsets[len(indices)] = int32(len(data))
		out.Data = data
	case TypeList:
		if len(source.Children) != 1 {
			return nil, fmt.Errorf("%w: invalid source list", ErrInvalidData)
		}
		child := emptyArrayLike(source.Children[0])
		out.Offsets = make([]int32, len(indices)+1)
		for i, index := range indices {
			if !effectiveValid[i] {
				out.Offsets[i+1] = out.Offsets[i]
				continue
			}
			start := int(source.Offsets[source.ValueOffset+int(index)])
			end := int(source.Offsets[source.ValueOffset+int(index)+1])
			part, err := source.Children[0].Slice(start, end-start)
			if err != nil {
				return nil, err
			}
			child, err = concatArrays(child, part)
			if err != nil {
				return nil, err
			}
			value := child.Length
			if value > int(^uint32(0)>>1) {
				return nil, fmt.Errorf("%w: gathered list too large", ErrInvalidData)
			}
			out.Offsets[i+1] = int32(value)
		}
		out.Children[0] = child
	case TypeStruct:
		for i := range source.Children {
			childSource, err := source.Children[i].Slice(source.ValueOffset, source.Length)
			if err != nil {
				return nil, err
			}
			child, err := gatherArray(childSource, indices, effectiveValid)
			if err != nil {
				return nil, err
			}
			out.Children[i] = child
		}
	default:
		return nil, fmt.Errorf("%w: unsupported gather type %s", ErrInvalidData, source.Type)
	}
	return out, nil
}

func emptyArrayLike(source *Array) *Array {
	out := &Array{Type: source.Type, Children: make([]*Array, len(source.Children))}
	switch source.Type {
	case TypeUtf8, TypeBinary, TypeList:
		out.Offsets = []int32{0}
	}
	for i := range source.Children {
		out.Children[i] = emptyArrayLike(source.Children[i])
	}
	return out
}

func cloneArray(source *Array) (*Array, error) {
	if source == nil {
		return nil, fmt.Errorf("%w: nil array", ErrInvalidData)
	}
	out := *source
	out.Validity = append([]byte(nil), source.Validity...)
	out.Int32Values = append([]int32(nil), source.Int32Values...)
	out.Int64Values = append([]int64(nil), source.Int64Values...)
	out.Float64Values = append([]float64(nil), source.Float64Values...)
	out.Offsets = append([]int32(nil), source.Offsets...)
	out.Data = append([]byte(nil), source.Data...)
	out.Children = make([]*Array, len(source.Children))
	for i := range source.Children {
		child, err := cloneArray(source.Children[i])
		if err != nil {
			return nil, err
		}
		out.Children[i] = child
	}
	return &out, nil
}

func cloneFieldShape(field Field) Field {
	out := field
	out.Children = make([]Field, len(field.Children))
	for i := range field.Children {
		out.Children[i] = cloneFieldShape(field.Children[i])
	}
	return out
}

func concatArrays(a, b *Array) (*Array, error) {
	if a == nil || b == nil {
		return nil, fmt.Errorf("%w: nil concat array", ErrInvalidData)
	}
	if !sameArrayShape(a, b) {
		return nil, fmt.Errorf("%w: cannot concatenate arrays with different types", ErrInvalidData)
	}
	if a.IsDictionary || b.IsDictionary {
		return nil, fmt.Errorf("%w: cannot concatenate dictionary index arrays", ErrInvalidData)
	}
	if err := a.validateView(); err != nil {
		return nil, err
	}
	if err := b.validateView(); err != nil {
		return nil, err
	}
	if countNulls(a.Validity, a.ValidityOffset, a.Length) != a.NullCount ||
		countNulls(b.Validity, b.ValidityOffset, b.Length) != b.NullCount {
		return nil, fmt.Errorf("%w: concat null_count does not match bitmap", ErrInvalidData)
	}

	out := &Array{
		Type:      a.Type,
		Length:    a.Length + b.Length,
		NullCount: a.NullCount + b.NullCount,
	}
	if out.NullCount > 0 {
		out.Validity = make([]byte, (out.Length+7)/8)
		for i := 0; i < a.Length; i++ {
			if a.IsValid(i) {
				out.Validity[i/8] |= 1 << uint(i%8)
			}
		}
		for i := 0; i < b.Length; i++ {
			if b.IsValid(i) {
				position := a.Length + i
				out.Validity[position/8] |= 1 << uint(position%8)
			}
		}
	}

	switch a.Type {
	case TypeInt32:
		out.Int32Values = append(out.Int32Values, a.Int32Values[a.ValueOffset:a.ValueOffset+a.Length]...)
		out.Int32Values = append(out.Int32Values, b.Int32Values[b.ValueOffset:b.ValueOffset+b.Length]...)
	case TypeInt64:
		out.Int64Values = append(out.Int64Values, a.Int64Values[a.ValueOffset:a.ValueOffset+a.Length]...)
		out.Int64Values = append(out.Int64Values, b.Int64Values[b.ValueOffset:b.ValueOffset+b.Length]...)
	case TypeFloat64:
		out.Float64Values = append(out.Float64Values, a.Float64Values[a.ValueOffset:a.ValueOffset+a.Length]...)
		out.Float64Values = append(out.Float64Values, b.Float64Values[b.ValueOffset:b.ValueOffset+b.Length]...)
	case TypeUtf8, TypeBinary:
		offsets, data, err := encodeBinaryView(a)
		if err != nil {
			return nil, err
		}
		bOffsets, bData, err := encodeBinaryView(b)
		if err != nil {
			return nil, err
		}
		out.Data = append(out.Data, data...)
		if len(out.Data) > math.MaxInt32 {
			return nil, fmt.Errorf("%w: concatenated binary data exceeds int32 offsets", ErrInvalidData)
		}
		base := int32(len(out.Data))
		out.Data = append(out.Data, bData...)
		out.Offsets = make([]int32, out.Length+1)
		copy(out.Offsets, offsets)
		for i := 1; i <= b.Length; i++ {
			out.Offsets[a.Length+i] = base + bOffsets[i]
		}
	case TypeList:
		if len(a.Children) != 1 || len(b.Children) != 1 {
			return nil, fmt.Errorf("%w: invalid list concatenation", ErrInvalidData)
		}
		aStart := int(a.Offsets[a.ValueOffset])
		aEnd := int(a.Offsets[a.ValueOffset+a.Length])
		bStart := int(b.Offsets[b.ValueOffset])
		bEnd := int(b.Offsets[b.ValueOffset+b.Length])
		aChild, err := a.Children[0].Slice(aStart, aEnd-aStart)
		if err != nil {
			return nil, err
		}
		bChild, err := b.Children[0].Slice(bStart, bEnd-bStart)
		if err != nil {
			return nil, err
		}
		child, err := concatArrays(aChild, bChild)
		if err != nil {
			return nil, err
		}
		out.Children = []*Array{child}
		out.Offsets = make([]int32, out.Length+1)
		for i := 0; i <= a.Length; i++ {
			out.Offsets[i] = a.Offsets[a.ValueOffset+i] - int32(aStart)
		}
		for i := 1; i <= b.Length; i++ {
			value := int64(b.Offsets[b.ValueOffset+i]) - int64(bStart) + int64(aEnd-aStart)
			if value > int64(^uint32(0)>>1) {
				return nil, fmt.Errorf("%w: concatenated list offset overflow", ErrInvalidData)
			}
			out.Offsets[a.Length+i] = int32(value)
		}
	case TypeStruct:
		if len(a.Children) != len(b.Children) {
			return nil, fmt.Errorf("%w: struct child mismatch", ErrInvalidData)
		}
		out.Children = make([]*Array, len(a.Children))
		for i := range a.Children {
			aChild, err := a.Children[i].Slice(a.ValueOffset, a.Length)
			if err != nil {
				return nil, err
			}
			bChild, err := b.Children[i].Slice(b.ValueOffset, b.Length)
			if err != nil {
				return nil, err
			}
			out.Children[i], err = concatArrays(aChild, bChild)
			if err != nil {
				return nil, err
			}
		}
	default:
		return nil, fmt.Errorf("%w: unsupported concat type %s", ErrInvalidData, a.Type)
	}
	return out, nil
}

func sameArrayShape(a, b *Array) bool {
	if a.Type != b.Type || len(a.Children) != len(b.Children) {
		return false
	}
	for i := range a.Children {
		if !sameArrayShape(a.Children[i], b.Children[i]) {
			return false
		}
	}
	return true
}
