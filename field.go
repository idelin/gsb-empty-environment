package qpack

import "fmt"

type fieldEncoding uint8

const (
	fieldStaticIndexed fieldEncoding = iota
	fieldDynamicIndexed
	fieldLiteralStaticName
	fieldLiteralDynamicName
	fieldLiteralName
)

type analyzedField struct {
	field    HeaderField
	encoding fieldEncoding
	index    uint64
	absolute uint64
	nameWire []byte
	huffman  bool
}

func analyzeField(field HeaderField, table *DynamicTable) (analyzedField, uint64) {
	result := analyzedField{field: field}
	if !field.Sensitive {
		if index, ok := FindStatic(field.Name, field.Value); ok {
			result.encoding = fieldStaticIndexed
			result.index = index
			return result, 0
		}
		if entry, ok := table.FindExact(field.Name, field.Value); ok {
			result.encoding = fieldDynamicIndexed
			result.absolute = entry.AbsoluteIndex
			return result, entry.AbsoluteIndex + 1
		}
	}
	if index, ok := FindStaticName(field.Name); ok {
		result.encoding = fieldLiteralStaticName
		result.index = index
		return result, 0
	}
	if !field.Sensitive {
		if entry, ok := table.FindName(field.Name); ok {
			result.encoding = fieldLiteralDynamicName
			result.absolute = entry.AbsoluteIndex
			return result, entry.AbsoluteIndex + 1
		}
	}
	result.encoding = fieldLiteralName
	nameWire := []byte(field.Name)
	if HuffmanEncodeLength(field.Name) < uint64(len(field.Name)) {
		nameWire = HuffmanEncode(field.Name)
		result.huffman = true
	}
	result.nameWire = nameWire
	return result, 0
}

func appendAnalyzedField(dst []byte, analyzed analyzedField, base uint64) ([]byte, error) {
	field := analyzed.field
	nameRefNeverIndex := byte(0)
	if field.Sensitive {
		nameRefNeverIndex = 0x20
	}
	literalNameNeverIndex := byte(0)
	if field.Sensitive {
		literalNameNeverIndex = 0x10
	}

	switch analyzed.encoding {
	case fieldStaticIndexed:
		return AppendPrefixedInt(dst, 0xc0, 6, analyzed.index)
	case fieldDynamicIndexed:
		if analyzed.absolute >= base {
			return dst, ErrInvalidIndex
		}
		return AppendPrefixedInt(dst, 0x80, 6, base-analyzed.absolute-1)
	case fieldLiteralStaticName:
		first := byte(0x50) | nameRefNeverIndex
		dst, err := AppendPrefixedInt(dst, first, 4, analyzed.index)
		if err != nil {
			return dst, err
		}
		return EncodeString(dst, field.Value, true)
	case fieldLiteralDynamicName:
		if analyzed.absolute >= base {
			return dst, ErrInvalidIndex
		}
		first := byte(0x40) | nameRefNeverIndex
		dst, err := AppendPrefixedInt(dst, first, 4, base-analyzed.absolute-1)
		if err != nil {
			return dst, err
		}
		return EncodeString(dst, field.Value, true)
	case fieldLiteralName:
		first := byte(0x20) | literalNameNeverIndex
		if analyzed.huffman {
			first |= 0x08
		}
		dst, err := AppendPrefixedInt(dst, first, 3, uint64(len(analyzed.nameWire)))
		if err != nil {
			return dst, err
		}
		dst = append(dst, analyzed.nameWire...)
		return EncodeString(dst, field.Value, true)
	default:
		return dst, fmt.Errorf("qpack: unknown field encoding")
	}
}
