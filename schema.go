package arrowipc

import (
	"encoding/binary"
	"fmt"
	"unicode/utf8"
)

const (
	metadataVersionV5 int16 = 4

	messageHeaderSchema          uint8 = 1
	messageHeaderDictionaryBatch uint8 = 2
	messageHeaderRecordBatch     uint8 = 3

	typeIDInt           uint8 = 2
	typeIDFloatingPoint uint8 = 3
	typeIDBinary        uint8 = 4
	typeIDUtf8          uint8 = 5
	typeIDList          uint8 = 12
	typeIDStruct        uint8 = 13

	precisionDouble int16 = 2
)

func (t DataType) arrowTypeID() (uint8, error) {
	switch t {
	case TypeInt32, TypeInt64:
		return typeIDInt, nil
	case TypeFloat64:
		return typeIDFloatingPoint, nil
	case TypeUtf8:
		return typeIDUtf8, nil
	case TypeBinary:
		return typeIDBinary, nil
	case TypeList:
		return typeIDList, nil
	case TypeStruct:
		return typeIDStruct, nil
	default:
		return 0, fmt.Errorf("%w: unsupported Arrow type %s", ErrInvalidData, t)
	}
}

func validateSchema(schema Schema) error {
	for i := range schema.Fields {
		if err := validateField(schema.Fields[i], fmt.Sprintf("field %d", i)); err != nil {
			return err
		}
	}

	dictionaries := make(map[int64]Field)
	var walk func(Field, string) error
	walk = func(field Field, path string) error {
		if field.Dictionary != nil {
			if previous, ok := dictionaries[field.Dictionary.ID]; ok {
				if !sameValueShape(previous, field) {
					return fmt.Errorf("%w: dictionary id %d has inconsistent value type at %s",
						ErrInvalidData, field.Dictionary.ID, path)
				}
			} else {
				dictionaries[field.Dictionary.ID] = field
			}
		}
		for i := range field.Children {
			if err := walk(field.Children[i], fmt.Sprintf("%s.children[%d]", path, i)); err != nil {
				return err
			}
		}
		return nil
	}
	for i := range schema.Fields {
		if err := walk(schema.Fields[i], fmt.Sprintf("field %d", i)); err != nil {
			return err
		}
	}
	return nil
}

func validateField(field Field, path string) error {
	if !utf8.ValidString(field.Name) {
		return fmt.Errorf("%w: %s has invalid UTF-8 name", ErrInvalidData, path)
	}
	if !field.Type.valid() {
		return fmt.Errorf("%w: %s has unknown type", ErrInvalidData, path)
	}
	switch field.Type {
	case TypeList:
		if len(field.Children) != 1 {
			return fmt.Errorf("%w: %s list requires exactly one child", ErrInvalidData, path)
		}
	case TypeStruct:
		// Struct may have zero or more children.
	default:
		if len(field.Children) != 0 {
			return fmt.Errorf("%w: %s primitive type cannot have children", ErrInvalidData, path)
		}
	}
	if field.Dictionary != nil {
		switch field.Dictionary.IndexType {
		case TypeInt32, TypeInt64:
		default:
			return fmt.Errorf("%w: %s dictionary index type must be int32 or int64", ErrInvalidData, path)
		}
	}
	for i := range field.Children {
		if err := validateField(field.Children[i], fmt.Sprintf("%s.children[%d]", path, i)); err != nil {
			return err
		}
	}
	return nil
}

func sameValueShape(a, b Field) bool {
	if a.Type != b.Type || len(a.Children) != len(b.Children) {
		return false
	}
	for i := range a.Children {
		if !sameValueShape(a.Children[i], b.Children[i]) {
			return false
		}
	}
	return true
}

func buildSchemaTable(b *fbBuilder, schema Schema) (int, error) {
	if err := validateSchema(schema); err != nil {
		return 0, err
	}
	fields := make([]int, len(schema.Fields))
	for i := range schema.Fields {
		off, err := buildFieldTable(b, schema.Fields[i])
		if err != nil {
			return 0, err
		}
		fields[i] = off
	}
	fieldsVector := b.createUOffsetVector(fields)

	b.startObject(4)
	b.prependUOffsetSlot(1, fieldsVector)
	return b.endObject(), nil
}

func buildFieldTable(b *fbBuilder, field Field) (int, error) {
	name := b.createString(field.Name)
	children := make([]int, len(field.Children))
	for i := range field.Children {
		child, err := buildFieldTable(b, field.Children[i])
		if err != nil {
			return 0, err
		}
		children[i] = child
	}
	childrenVector := b.createUOffsetVector(children)
	typeTable, typeID, err := buildTypeTable(b, field)
	if err != nil {
		return 0, err
	}
	dictionary := 0
	if field.Dictionary != nil {
		dictionary = buildDictionaryEncodingTable(b, *field.Dictionary)
	}

	b.startObject(7)
	b.prependUOffsetSlot(0, name)
	b.prependBoolSlot(1, field.Nullable)
	b.prependUint8Slot(2, typeID, 0)
	b.prependUOffsetSlot(3, typeTable)
	b.prependUOffsetSlot(4, dictionary)
	b.prependUOffsetSlot(5, childrenVector)
	return b.endObject(), nil
}

func buildTypeTable(b *fbBuilder, field Field) (int, uint8, error) {
	typeID, err := field.Type.arrowTypeID()
	if err != nil {
		return 0, 0, err
	}
	switch field.Type {
	case TypeInt32, TypeInt64:
		b.startObject(2)
		bitWidth := int32(32)
		if field.Type == TypeInt64 {
			bitWidth = 64
		}
		b.prependInt32Slot(0, bitWidth, 0)
		b.prependBoolSlot(1, true)
		return b.endObject(), typeID, nil
	case TypeFloat64:
		b.startObject(1)
		b.prependInt16Slot(0, precisionDouble, 0)
		return b.endObject(), typeID, nil
	case TypeUtf8, TypeBinary, TypeList, TypeStruct:
		b.startObject(0)
		return b.endObject(), typeID, nil
	default:
		return 0, 0, fmt.Errorf("%w: unsupported Arrow type %s", ErrInvalidData, field.Type)
	}
}

func buildDictionaryEncodingTable(b *fbBuilder, encoding DictionaryEncoding) int {
	indexType, _ := buildIntTable(b, encoding.IndexType)
	b.startObject(4)
	b.prependInt64Slot(0, encoding.ID, 0)
	b.prependUOffsetSlot(1, indexType)
	b.prependBoolSlot(2, encoding.IsOrdered)
	return b.endObject()
}

func buildIntTable(b *fbBuilder, dataType DataType) (int, error) {
	bitWidth := int32(0)
	switch dataType {
	case TypeInt32:
		bitWidth = 32
	case TypeInt64:
		bitWidth = 64
	default:
		return 0, fmt.Errorf("%w: %s is not an integer type", ErrInvalidData, dataType)
	}
	b.startObject(2)
	b.prependInt32Slot(0, bitWidth, 0)
	b.prependBoolSlot(1, true)
	return b.endObject(), nil
}

func parseSchemaTable(t fbTable) (*Schema, error) {
	endianness, err := t.int16(0, 0)
	if err != nil {
		return nil, err
	}
	if endianness != 0 {
		return nil, fmt.Errorf("%w: only little-endian schemas are supported", ErrInvalidFrame)
	}

	fieldOffsets, present, err := t.uoffsetVector(1)
	if err != nil {
		return nil, err
	}
	if !present {
		return nil, fmt.Errorf("%w: schema has no fields vector", ErrInvalidFrame)
	}
	schema := &Schema{}
	if len(fieldOffsets) > 0 {
		schema.Fields = make([]Field, len(fieldOffsets))
		for i, offset := range fieldOffsets {
			fieldTable, err := openFBTable(t.buf, offset)
			if err != nil {
				return nil, err
			}
			field, err := parseFieldTable(fieldTable)
			if err != nil {
				return nil, fmt.Errorf("field %d: %w", i, err)
			}
			schema.Fields[i] = field
		}
	}
	if err := validateSchema(*schema); err != nil {
		return nil, err
	}
	return schema, nil
}

func parseFieldTable(t fbTable) (Field, error) {
	name, _, err := t.string(0)
	if err != nil {
		return Field{}, err
	}
	nullable, err := t.bool(1)
	if err != nil {
		return Field{}, err
	}
	typeID, err := t.uint8(2, 0)
	if err != nil {
		return Field{}, err
	}
	typeTable, ok, err := t.table(3)
	if err != nil {
		return Field{}, err
	}
	if !ok {
		return Field{}, fmt.Errorf("%w: field type table missing", ErrInvalidFrame)
	}

	childOffsets, _, err := t.uoffsetVector(5)
	if err != nil {
		return Field{}, err
	}
	var children []Field
	if len(childOffsets) > 0 {
		children = make([]Field, len(childOffsets))
		for i, offset := range childOffsets {
			childTable, err := openFBTable(t.buf, offset)
			if err != nil {
				return Field{}, err
			}
			children[i], err = parseFieldTable(childTable)
			if err != nil {
				return Field{}, err
			}
		}
	}

	dataType, err := parseTypeTable(typeID, typeTable)
	if err != nil {
		return Field{}, err
	}
	field := Field{
		Name:     name,
		Nullable: nullable,
		Type:     dataType,
		Children: children,
	}

	dictionaryTable, ok, err := t.table(4)
	if err != nil {
		return Field{}, err
	}
	if ok {
		encoding, err := parseDictionaryEncodingTable(dictionaryTable)
		if err != nil {
			return Field{}, err
		}
		field.Dictionary = &encoding
	}
	if err := validateField(field, "field"); err != nil {
		return Field{}, err
	}
	return field, nil
}

func parseTypeTable(typeID uint8, table fbTable) (DataType, error) {
	switch typeID {
	case typeIDInt:
		bitWidth, err := table.int32(0, 0)
		if err != nil {
			return 0, err
		}
		signed, err := table.bool(1)
		if err != nil {
			return 0, err
		}
		if !signed {
			return 0, fmt.Errorf("%w: unsigned integers are not supported", ErrInvalidFrame)
		}
		switch bitWidth {
		case 32:
			return TypeInt32, nil
		case 64:
			return TypeInt64, nil
		default:
			return 0, fmt.Errorf("%w: unsupported integer width %d", ErrInvalidFrame, bitWidth)
		}
	case typeIDFloatingPoint:
		precision, err := table.int16(0, 0)
		if err != nil {
			return 0, err
		}
		if precision != precisionDouble {
			return 0, fmt.Errorf("%w: only float64 is supported", ErrInvalidFrame)
		}
		return TypeFloat64, nil
	case typeIDUtf8:
		return TypeUtf8, nil
	case typeIDBinary:
		return TypeBinary, nil
	case typeIDList:
		return TypeList, nil
	case typeIDStruct:
		return TypeStruct, nil
	default:
		return 0, fmt.Errorf("%w: unsupported Arrow type id %d", ErrInvalidFrame, typeID)
	}
}

func parseDictionaryEncodingTable(t fbTable) (DictionaryEncoding, error) {
	id, err := t.int64(0, 0)
	if err != nil {
		return DictionaryEncoding{}, err
	}
	indexTable, ok, err := t.table(1)
	if err != nil {
		return DictionaryEncoding{}, err
	}
	if !ok {
		return DictionaryEncoding{}, fmt.Errorf("%w: dictionary index type missing", ErrInvalidFrame)
	}
	bitWidth, err := indexTable.int32(0, 0)
	if err != nil {
		return DictionaryEncoding{}, err
	}
	signed, err := indexTable.bool(1)
	if err != nil {
		return DictionaryEncoding{}, err
	}
	if !signed {
		return DictionaryEncoding{}, fmt.Errorf("%w: signed dictionary indices required", ErrInvalidFrame)
	}
	var indexType DataType
	switch bitWidth {
	case 32:
		indexType = TypeInt32
	case 64:
		indexType = TypeInt64
	default:
		return DictionaryEncoding{}, fmt.Errorf("%w: unsupported dictionary index width %d", ErrInvalidFrame, bitWidth)
	}
	isOrdered, err := t.bool(2)
	if err != nil {
		return DictionaryEncoding{}, err
	}
	dictionaryKind, err := t.int16(3, 0)
	if err != nil {
		return DictionaryEncoding{}, err
	}
	if dictionaryKind != 0 {
		return DictionaryEncoding{}, fmt.Errorf("%w: unsupported dictionary kind %d", ErrInvalidFrame, dictionaryKind)
	}
	return DictionaryEncoding{ID: id, IndexType: indexType, IsOrdered: isOrdered}, nil
}

// dictionaryField finds the value field registered for a dictionary id.
func dictionaryField(schema Schema, id int64) (Field, bool) {
	var found Field
	ok := false
	var walk func(Field) bool
	walk = func(field Field) bool {
		if field.Dictionary != nil && field.Dictionary.ID == id {
			if !ok {
				valueField := field
				valueField.Name = ""
				valueField.Nullable = true
				valueField.Dictionary = nil
				found = valueField
				ok = true
			}
			return true
		}
		for i := range field.Children {
			if walk(field.Children[i]) {
				return true
			}
		}
		return false
	}
	for i := range schema.Fields {
		if walk(schema.Fields[i]) {
			break
		}
	}
	return found, ok
}

func writeInt32(buf []byte, value int32) {
	binary.LittleEndian.PutUint32(buf, uint32(value))
}
