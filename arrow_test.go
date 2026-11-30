package arrowipc

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"reflect"
	"testing"
)

func TestSchemaRoundTrip(t *testing.T) {
	schema := Schema{Fields: []Field{
		{Name: "i32", Nullable: true, Type: TypeInt32},
		{Name: "i64", Type: TypeInt64},
		{Name: "f64", Type: TypeFloat64},
		{Name: "s", Type: TypeUtf8},
		{Name: "b", Type: TypeBinary},
		{Name: "l", Type: TypeList, Children: []Field{{Name: "item", Type: TypeInt32}}},
		{Name: "st", Type: TypeStruct, Children: []Field{
			{Name: "a", Type: TypeUtf8},
			{Name: "b", Type: TypeList, Children: []Field{{Name: "item", Type: TypeInt64}}},
		}},
		{Name: "dict", Type: TypeUtf8, Dictionary: &DictionaryEncoding{ID: 7, IndexType: TypeInt32}},
	}}
	data, err := MarshalSchema(schema)
	if err != nil {
		t.Fatal(err)
	}
	frame, err := ReadFrame(bytes.NewReader(data))
	if err != nil {
		t.Fatal(err)
	}
	if frame.Message.Schema == nil {
		t.Fatal("schema message not decoded")
	}
	if !reflect.DeepEqual(schema, *frame.Message.Schema) {
		t.Fatalf("schema mismatch\n got: %#v\nwant: %#v", *frame.Message.Schema, schema)
	}
}

func TestRecordBatchAllTypesRoundTrip(t *testing.T) {
	validity := validityWithNulls(5, 1, 3)
	int32Values := []int32{1, -2, 3, 4, 5}
	int64Values := []int64{1 << 40, -2, 3, 4, 5}
	floatValues := []float64{1.25, -2.5, 0, 4, 5.5}
	utf8Values := []string{"one", "", "é", "", "five"}
	binaryValues := [][]byte{{1}, nil, {2, 3}, nil, {4, 5, 6}}
	listOffsets := []int32{0, 2, 2, 5, 5, 6}
	listChild := NewInt32Array([]int32{10, 11, 12, 13, 14, 15}, validityWithNulls(6, 1), 1)
	structUTF8 := NewUtf8Strings([]string{"a", "b", "c", "d", "e"}, validityWithNulls(5, 2), 1)
	structList := NewListArray(
		[]int32{0, 1, 3, 3, 4, 5},
		NewInt64Array([]int64{100, 101, 102, 103, 104}, nil, 0),
		nil,
		0,
	)

	schema := Schema{Fields: []Field{
		{Name: "i32", Nullable: true, Type: TypeInt32},
		{Name: "i64", Nullable: true, Type: TypeInt64},
		{Name: "f64", Nullable: true, Type: TypeFloat64},
		{Name: "s", Nullable: true, Type: TypeUtf8},
		{Name: "b", Nullable: true, Type: TypeBinary},
		{Name: "l", Nullable: true, Type: TypeList, Children: []Field{{Name: "item", Nullable: true, Type: TypeInt32}}},
		{Name: "st", Nullable: true, Type: TypeStruct, Children: []Field{
			{Name: "a", Nullable: true, Type: TypeUtf8},
			{Name: "b", Type: TypeList, Children: []Field{{Name: "item", Type: TypeInt64}}},
		}},
		{Name: "d", Nullable: true, Type: TypeUtf8, Dictionary: &DictionaryEncoding{ID: 7, IndexType: TypeInt32}},
	}}
	batch := RecordBatch{Length: 5, Columns: []*Array{
		NewInt32Array(int32Values, validity, 2),
		NewInt64Array(int64Values, validity, 2),
		NewFloat64Array(floatValues, validity, 2),
		NewUtf8Strings(utf8Values, validity, 2),
		NewBinarySlices(binaryValues, validity, 2),
		NewListArray(listOffsets, listChild, validityWithNulls(5, 4), 1),
		NewStructArray([]*Array{structUTF8, structList}, validityWithNulls(5, 0), 1),
		NewDictionaryArray(7, TypeUtf8, TypeInt32, []int32{0, 1, 0, 1, 1}, validityWithNulls(5, 4), 1),
	}}

	frameBytes, err := MarshalRecordBatch(schema, batch)
	if err != nil {
		t.Fatal(err)
	}
	frame, err := ReadFrame(bytes.NewReader(frameBytes))
	if err != nil {
		t.Fatal(err)
	}
	store := NewDictionaryStore()
	if err := store.RegisterSchema(schema); err != nil {
		t.Fatal(err)
	}
	if err := store.Apply(7, false, NewUtf8Strings([]string{"red", "blue"}, nil, 0)); err != nil {
		t.Fatal(err)
	}
	decoded, err := frame.DecodeRecordBatch(schema, store)
	if err != nil {
		t.Fatal(err)
	}
	if decoded.Length != batch.Length {
		t.Fatalf("length = %d", decoded.Length)
	}
	for i := range batch.Columns {
		if err := assertArrayEqual(batch.Columns[i], decoded.Columns[i]); err != nil {
			t.Fatalf("column %d: %v", i, err)
		}
	}

	materialized, err := decoded.Materialize(store)
	if err != nil {
		t.Fatal(err)
	}
	if got := stringAt(materialized.Columns[7], 1); got != "blue" {
		t.Fatalf("materialized dictionary value = %q", got)
	}
	if got := stringAt(materialized.Columns[7], 2); got != "red" {
		t.Fatalf("materialized dictionary value = %q", got)
	}
}

func TestNestedListStructSliceWithNonByteAlignedValidity(t *testing.T) {
	utf8Child := NewUtf8Strings(
		[]string{"s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11"},
		validityWithNulls(12, 2, 8),
		2,
	)
	intChild := NewInt32Array(
		[]int32{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
		validityWithNulls(12, 5),
		1,
	)
	structChild := NewStructArray(
		[]*Array{utf8Child, intChild},
		validityWithNulls(12, 0, 3, 6, 9),
		4,
	)
	list := NewListArray(
		[]int32{0, 3, 3, 7, 8, 10, 12},
		structChild,
		validityWithNulls(6, 1, 4),
		2,
	)
	schema := Schema{Fields: []Field{{
		Name:     "records",
		Nullable: true,
		Type:     TypeList,
		Children: []Field{{
			Name:     "item",
			Nullable: true,
			Type:     TypeStruct,
			Children: []Field{
				{Name: "text", Nullable: true, Type: TypeUtf8},
				{Name: "number", Nullable: true, Type: TypeInt32},
			},
		}},
	}}}
	batch := RecordBatch{Length: 6, Columns: []*Array{list}}

	sliced, err := batch.Slice(1, 4)
	if err != nil {
		t.Fatal(err)
	}
	if sliced.Columns[0].ValidityOffset != 1 {
		t.Fatalf("parent validity offset = %d", sliced.Columns[0].ValidityOffset)
	}
	frameBytes, err := MarshalRecordBatch(schema, *sliced)
	if err != nil {
		t.Fatal(err)
	}
	frame, err := ReadFrame(bytes.NewReader(frameBytes))
	if err != nil {
		t.Fatal(err)
	}
	nodes := frame.Message.RecordBatch.Nodes
	if len(nodes) != 4 {
		t.Fatalf("field node count = %d", len(nodes))
	}
	if nodes[0].Length != 4 || nodes[0].NullCount != 2 {
		t.Fatalf("list node = %+v", nodes[0])
	}
	if nodes[1].Length != 7 || nodes[1].NullCount != 3 {
		t.Fatalf("struct child node = %+v", nodes[1])
	}

	decoded, err := frame.DecodeRecordBatch(schema, nil)
	if err != nil {
		t.Fatal(err)
	}
	decodedList := decoded.Columns[0]
	if got, want := decodedList.Offsets, []int32{0, 0, 4, 5, 7}; !reflect.DeepEqual(got, want) {
		t.Fatalf("rebased offsets = %v, want %v", got, want)
	}
	if decodedList.NullCount != 2 {
		t.Fatalf("list null_count = %d", decodedList.NullCount)
	}
	decodedStruct := decodedList.Children[0]
	if decodedStruct.Length != 7 || decodedStruct.NullCount != 3 {
		t.Fatalf("struct length/null = %d/%d", decodedStruct.Length, decodedStruct.NullCount)
	}
	for _, i := range []int{0, 3, 6} {
		if decodedStruct.IsValid(i) {
			t.Fatalf("struct row %d should be null", i)
		}
	}
	for _, i := range []int{1, 2, 4, 5} {
		if !decodedStruct.IsValid(i) {
			t.Fatalf("struct row %d should be valid", i)
		}
	}
	if got := stringAt(decodedStruct.Children[0], 1); got != "s4" {
		t.Fatalf("nested utf8 = %q", got)
	}
	if got := decodedStruct.Children[1].Int32Values[decodedStruct.Children[1].ValueOffset+1]; got != 4 {
		t.Fatalf("nested int = %d", got)
	}
	if err := assertArrayEqual(decodedList.Children[0], decodedList.Children[0]); err != nil {
		t.Fatal(err)
	}
}

func TestDictionaryDeltaReplaceAndBounds(t *testing.T) {
	schema := Schema{Fields: []Field{{
		Name:       "color",
		Nullable:   true,
		Type:       TypeUtf8,
		Dictionary: &DictionaryEncoding{ID: 9, IndexType: TypeInt32},
	}}}
	store := NewDictionaryStore()
	if err := store.RegisterSchema(schema); err != nil {
		t.Fatal(err)
	}

	if err := store.Apply(9, true, NewUtf8Strings([]string{"x"}, nil, 0)); !errors.Is(err, ErrDictionary) {
		t.Fatalf("delta without base error = %v", err)
	}
	applyFrame := func(delta bool, values *Array) {
		t.Helper()
		frameBytes, err := MarshalDictionaryBatch(9, delta, values)
		if err != nil {
			t.Fatal(err)
		}
		frame, err := ReadFrame(bytes.NewReader(frameBytes))
		if err != nil {
			t.Fatal(err)
		}
		if err := frame.ApplyDictionary(schema, store); err != nil {
			t.Fatal(err)
		}
	}
	decode := func(indices []int32, validity []byte, nulls int) (*RecordBatch, error) {
		t.Helper()
		batch := RecordBatch{
			Length: len(indices),
			Columns: []*Array{
				NewDictionaryArray(9, TypeUtf8, TypeInt32, indices, validity, nulls),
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
		return frame.DecodeRecordBatch(schema, store)
	}

	applyFrame(false, NewUtf8Strings([]string{"a", "b"}, nil, 0))
	first, err := decode([]int32{0, 1, 0}, nil, 0)
	if err != nil {
		t.Fatal(err)
	}
	if got := materializedStrings(t, first, store); !reflect.DeepEqual(got, []string{"a", "b", "a"}) {
		t.Fatalf("first dictionary materialization = %v", got)
	}

	applyFrame(true, NewUtf8Strings([]string{"c", "d"}, nil, 0))
	if length, _ := store.Len(9); length != 4 {
		t.Fatalf("dictionary length after delta = %d", length)
	}
	second, err := decode([]int32{0, 3, 2}, nil, 0)
	if err != nil {
		t.Fatal(err)
	}
	if got := materializedStrings(t, second, store); !reflect.DeepEqual(got, []string{"a", "d", "c"}) {
		t.Fatalf("delta dictionary materialization = %v", got)
	}

	applyFrame(false, NewUtf8Strings([]string{"x", "y"}, nil, 0))
	if length, _ := store.Len(9); length != 2 {
		t.Fatalf("dictionary length after replacement = %d", length)
	}
	if _, err := decode([]int32{0, 3}, nil, 0); !errors.Is(err, ErrDictionary) {
		t.Fatalf("stale index error = %v", err)
	}
	third, err := decode([]int32{1}, nil, 0)
	if err != nil {
		t.Fatal(err)
	}
	if got := materializedStrings(t, third, store); !reflect.DeepEqual(got, []string{"y"}) {
		t.Fatalf("replacement dictionary materialization = %v", got)
	}
	applyFrame(false, NewUtf8Strings([]string{"x", ""}, validityWithNulls(2, 1), 1))
	nullValueBatch, err := decode([]int32{1}, nil, 0)
	if err != nil {
		t.Fatal(err)
	}
	nullMaterialized, err := nullValueBatch.Materialize(store)
	if err != nil {
		t.Fatal(err)
	}
	if nullMaterialized.Columns[0].IsValid(0) {
		t.Fatal("null dictionary value must materialize as null")
	}

	if err := decodeBadNullCount(schema, store); !errors.Is(err, ErrInvalidFrame) {
		t.Fatalf("null count mismatch error = %v", err)
	}
}

func TestDictionaryRequiresStoreAndNestedValueMaterialization(t *testing.T) {
	schema := Schema{Fields: []Field{{
		Name:     "lists",
		Nullable: true,
		Type:     TypeList,
		Children: []Field{{Name: "item", Type: TypeInt32}},
		Dictionary: &DictionaryEncoding{
			ID:        11,
			IndexType: TypeInt32,
		},
	}}}
	store := NewDictionaryStore()
	if err := store.RegisterSchema(schema); err != nil {
		t.Fatal(err)
	}
	values := NewListArray(
		[]int32{0, 2, 4},
		NewInt32Array([]int32{0, 1, 2, 3}, nil, 0),
		nil,
		0,
	)
	dictionaryFrame, err := MarshalDictionaryBatch(11, false, values)
	if err != nil {
		t.Fatal(err)
	}
	frame, err := ReadFrame(bytes.NewReader(dictionaryFrame))
	if err != nil {
		t.Fatal(err)
	}
	if err := frame.ApplyDictionary(schema, store); err != nil {
		t.Fatal(err)
	}

	batch := RecordBatch{
		Length: 2,
		Columns: []*Array{
			NewDictionaryArray(11, TypeList, TypeInt32, []int32{1, 0}, nil, 0),
		},
	}
	batchFrame, err := MarshalRecordBatch(schema, batch)
	if err != nil {
		t.Fatal(err)
	}
	decodedFrame, err := ReadFrame(bytes.NewReader(batchFrame))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := decodedFrame.DecodeRecordBatch(schema, nil); !errors.Is(err, ErrDictionary) {
		t.Fatalf("missing dictionary store error = %v", err)
	}
	decoded, err := decodedFrame.DecodeRecordBatch(schema, store)
	if err != nil {
		t.Fatal(err)
	}
	materialized, err := decoded.Materialize(store)
	if err != nil {
		t.Fatal(err)
	}
	list := materialized.Columns[0]
	if !reflect.DeepEqual(list.Offsets, []int32{0, 2, 4}) {
		t.Fatalf("materialized list offsets = %v", list.Offsets)
	}
	if !reflect.DeepEqual(list.Children[0].Int32Values, []int32{2, 3, 0, 1}) {
		t.Fatalf("materialized list values = %v", list.Children[0].Int32Values)
	}
}

func TestEmptyBatchAndEmptySliceRoundTrip(t *testing.T) {
	schema := Schema{Fields: []Field{
		{Name: "i", Type: TypeInt32},
		{Name: "s", Type: TypeUtf8},
		{Name: "l", Type: TypeList, Children: []Field{{Name: "item", Type: TypeInt32}}},
		{Name: "st", Type: TypeStruct, Children: []Field{{Name: "x", Type: TypeInt64}}},
	}}
	batch := RecordBatch{Length: 0, Columns: []*Array{
		NewInt32Array(nil, nil, 0),
		NewUtf8Strings(nil, nil, 0),
		NewListArray([]int32{0}, NewInt32Array(nil, nil, 0), nil, 0),
		NewStructArray([]*Array{NewInt64Array(nil, nil, 0)}, nil, 0),
	}}
	assertBatchFrameRoundTrip(t, schema, batch, nil)

	nonEmpty := RecordBatch{Length: 3, Columns: []*Array{
		NewInt32Array([]int32{1, 2, 3}, nil, 0),
		NewUtf8Strings([]string{"a", "bb", "ccc"}, nil, 0),
		NewListArray([]int32{0, 1, 2, 3}, NewInt32Array([]int32{1, 2, 3}, nil, 0), nil, 0),
		NewStructArray([]*Array{NewInt64Array([]int64{4, 5, 6}, nil, 0)}, nil, 0),
	}}
	for _, test := range []struct {
		offset int
		length int
	}{
		{0, 0}, {1, 0}, {2, 1}, {3, 0},
	} {
		sliced, err := nonEmpty.Slice(test.offset, test.length)
		if err != nil {
			t.Fatal(err)
		}
		assertBatchFrameRoundTrip(t, schema, *sliced, nil)
	}
}

func TestInt64DictionaryIndices(t *testing.T) {
	schema := Schema{Fields: []Field{{
		Name:       "d",
		Type:       TypeInt64,
		Dictionary: &DictionaryEncoding{ID: 12, IndexType: TypeInt64},
	}}}
	store := NewDictionaryStore()
	if err := store.RegisterSchema(schema); err != nil {
		t.Fatal(err)
	}
	if err := store.Apply(12, false, NewInt64Array([]int64{100, 200}, nil, 0)); err != nil {
		t.Fatal(err)
	}
	batch := RecordBatch{
		Length: 3,
		Columns: []*Array{
			NewDictionaryInt64Array(12, TypeInt64, []int64{1, 0, 1}, nil, 0),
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
	decoded, err := frame.DecodeRecordBatch(schema, store)
	if err != nil {
		t.Fatal(err)
	}
	materialized, err := decoded.Materialize(store)
	if err != nil {
		t.Fatal(err)
	}
	if got := materialized.Columns[0].Int64Values; !reflect.DeepEqual(got, []int64{200, 100, 200}) {
		t.Fatalf("materialized int64 dictionary = %v", got)
	}
}

func assertBatchFrameRoundTrip(t *testing.T, schema Schema, batch RecordBatch, store *DictionaryStore) {
	t.Helper()
	frameBytes, err := MarshalRecordBatch(schema, batch)
	if err != nil {
		t.Fatal(err)
	}
	frame, err := ReadFrame(bytes.NewReader(frameBytes))
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := frame.DecodeRecordBatch(schema, store)
	if err != nil {
		t.Fatal(err)
	}
	if decoded.Length != batch.Length {
		t.Fatalf("batch length = %d, want %d", decoded.Length, batch.Length)
	}
	for i := range batch.Columns {
		if err := assertArrayEqual(batch.Columns[i], decoded.Columns[i]); err != nil {
			t.Fatalf("column %d: %v", i, err)
		}
	}
}

func decodeBadNullCount(schema Schema, store *DictionaryStore) error {
	rb := RecordBatchMessage{
		Length: 1,
		Nodes:  []FieldNode{{Length: 1, NullCount: 0}},
		Buffers: []BufferRegion{
			{Offset: 0, Length: 1},
			{Offset: 8, Length: 4},
		},
	}
	body := make([]byte, 12)
	body[0] = 0
	returnValue, err := DecodeRecordBatch(schema, rb, body, store)
	if returnValue != nil {
		return fmt.Errorf("unexpected batch")
	}
	return err
}

func TestStreamWriterReader(t *testing.T) {
	schema := Schema{Fields: []Field{{
		Name:       "s",
		Type:       TypeUtf8,
		Dictionary: &DictionaryEncoding{ID: 3, IndexType: TypeInt32},
	}}}
	var buffer bytes.Buffer
	writer, err := NewStreamWriter(&buffer, schema)
	if err != nil {
		t.Fatal(err)
	}
	if err := writer.WriteDictionary(3, false, NewUtf8Strings([]string{"a", "b"}, nil, 0)); err != nil {
		t.Fatal(err)
	}
	batch := RecordBatch{
		Length: 3,
		Columns: []*Array{
			NewDictionaryArray(3, TypeUtf8, TypeInt32, []int32{0, 1, 0}, nil, 0),
		},
	}
	if err := writer.WriteBatch(batch); err != nil {
		t.Fatal(err)
	}
	if err := writer.WriteDictionary(3, true, NewUtf8Strings([]string{"c"}, nil, 0)); err != nil {
		t.Fatal(err)
	}
	secondBatch := RecordBatch{
		Length: 2,
		Columns: []*Array{
			NewDictionaryArray(3, TypeUtf8, TypeInt32, []int32{2, 0}, nil, 0),
		},
	}
	if err := writer.WriteBatch(secondBatch); err != nil {
		t.Fatal(err)
	}
	if err := writer.Close(); err != nil {
		t.Fatal(err)
	}
	if !bytes.HasSuffix(buffer.Bytes(), EOS()) {
		t.Fatal("stream does not end with EOS")
	}

	reader := NewStreamReader(bytes.NewReader(buffer.Bytes()))
	decoded, err := reader.Next()
	if err != nil {
		t.Fatal(err)
	}
	materialized, err := decoded.Materialize(reader.Dictionaries())
	if err != nil {
		t.Fatal(err)
	}
	if got := materializedStrings(t, materialized, reader.Dictionaries()); !reflect.DeepEqual(got, []string{"a", "b", "a"}) {
		t.Fatalf("stream materialization = %v", got)
	}
	second, err := reader.Next()
	if err != nil {
		t.Fatal(err)
	}
	if got := materializedStrings(t, second, reader.Dictionaries()); !reflect.DeepEqual(got, []string{"c", "a"}) {
		t.Fatalf("stream delta materialization = %v", got)
	}
	if _, err := reader.Next(); !errors.Is(err, io.EOF) {
		t.Fatalf("expected EOF after EOS, got %v", err)
	}
}

func validityWithNulls(length int, nulls ...int) []byte {
	bitmap := make([]byte, (length+7)/8)
	for i := 0; i < length; i++ {
		bitmap[i/8] |= 1 << uint(i%8)
	}
	for _, index := range nulls {
		bitmap[index/8] &^= 1 << uint(index%8)
	}
	return bitmap
}

func assertArrayEqual(want, got *Array) error {
	if want == nil || got == nil {
		if want != got {
			return fmt.Errorf("nil mismatch")
		}
		return nil
	}
	if want.Type != got.Type || want.Length != got.Length || want.NullCount != got.NullCount ||
		want.IsDictionary != got.IsDictionary {
		return fmt.Errorf("header mismatch: %+v vs %+v", *want, *got)
	}
	for i := 0; i < want.Length; i++ {
		if want.IsValid(i) != got.IsValid(i) {
			return fmt.Errorf("validity mismatch at %d", i)
		}
	}
	if want.IsDictionary {
		if want.DictionaryID != got.DictionaryID || want.IndexType != got.IndexType {
			return fmt.Errorf("dictionary metadata mismatch")
		}
		for i := 0; i < want.Length; i++ {
			w, _ := arrayIndex(want, i)
			g, _ := arrayIndex(got, i)
			if w != g {
				return fmt.Errorf("dictionary index mismatch at %d", i)
			}
		}
		return nil
	}
	switch want.Type {
	case TypeInt32:
		for i := 0; i < want.Length; i++ {
			if want.Int32Values[want.ValueOffset+i] != got.Int32Values[got.ValueOffset+i] {
				return fmt.Errorf("int32 mismatch at %d", i)
			}
		}
	case TypeInt64:
		for i := 0; i < want.Length; i++ {
			if want.Int64Values[want.ValueOffset+i] != got.Int64Values[got.ValueOffset+i] {
				return fmt.Errorf("int64 mismatch at %d", i)
			}
		}
	case TypeFloat64:
		for i := 0; i < want.Length; i++ {
			if want.Float64Values[want.ValueOffset+i] != got.Float64Values[got.ValueOffset+i] {
				return fmt.Errorf("float mismatch at %d", i)
			}
		}
	case TypeUtf8, TypeBinary:
		for i := 0; i < want.Length; i++ {
			ws := bytesAt(want, i)
			gs := bytesAt(got, i)
			if !bytes.Equal(ws, gs) {
				return fmt.Errorf("binary mismatch at %d", i)
			}
		}
	case TypeList:
		if len(want.Children) != 1 || len(got.Children) != 1 {
			return fmt.Errorf("list child mismatch")
		}
		wantBase := want.Offsets[want.ValueOffset]
		gotBase := got.Offsets[got.ValueOffset]
		for i := 0; i <= want.Length; i++ {
			if want.Offsets[want.ValueOffset+i]-wantBase != got.Offsets[got.ValueOffset+i]-gotBase {
				return fmt.Errorf("list offset mismatch at %d", i)
			}
		}
		wantStart := int(want.Offsets[want.ValueOffset])
		wantEnd := int(want.Offsets[want.ValueOffset+want.Length])
		gotStart := int(got.Offsets[got.ValueOffset])
		gotEnd := int(got.Offsets[got.ValueOffset+got.Length])
		wantChild, err := want.Children[0].Slice(wantStart, wantEnd-wantStart)
		if err != nil {
			return err
		}
		gotChild, err := got.Children[0].Slice(gotStart, gotEnd-gotStart)
		if err != nil {
			return err
		}
		return assertArrayEqual(wantChild, gotChild)
	case TypeStruct:
		if len(want.Children) != len(got.Children) {
			return fmt.Errorf("struct child count mismatch")
		}
		for i := range want.Children {
			wantChild, err := want.Children[i].Slice(want.ValueOffset, want.Length)
			if err != nil {
				return err
			}
			gotChild, err := got.Children[i].Slice(got.ValueOffset, got.Length)
			if err != nil {
				return err
			}
			if err := assertArrayEqual(wantChild, gotChild); err != nil {
				return fmt.Errorf("struct child %d: %w", i, err)
			}
		}
	}
	return nil
}

func bytesAt(array *Array, i int) []byte {
	start := array.Offsets[array.ValueOffset+i]
	end := array.Offsets[array.ValueOffset+i+1]
	return array.Data[start:end]
}

func stringAt(array *Array, i int) string {
	return string(bytesAt(array, i))
}

func materializedStrings(t *testing.T, batch *RecordBatch, store *DictionaryStore) []string {
	t.Helper()
	materialized, err := batch.Materialize(store)
	if err != nil {
		t.Fatal(err)
	}
	column := materialized.Columns[0]
	result := make([]string, column.Length)
	for i := 0; i < column.Length; i++ {
		if column.IsValid(i) {
			result[i] = stringAt(column, i)
		}
	}
	return result
}
