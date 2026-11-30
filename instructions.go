package qpack

// EncoderInstructionKind identifies an encoder stream instruction.
type EncoderInstructionKind uint8

const (
	EncoderSetDynamicTableCapacity EncoderInstructionKind = iota
	EncoderInsertWithNameReference
	EncoderInsertWithLiteralName
	EncoderDuplicate
)

// EncoderInstruction is a raw encoder stream instruction.
type EncoderInstruction struct {
	Kind       EncoderInstructionKind
	StaticName bool
	Index      uint64
	Name       string
	Value      string
	Capacity   uint64
}

// DecoderInstructionKind identifies a decoder stream instruction.
type DecoderInstructionKind uint8

const (
	DecoderInsertCountIncrement DecoderInstructionKind = iota
	DecoderSectionAcknowledgment
	DecoderStreamCancellation
)

// DecoderInstruction is one parsed decoder stream instruction.
type DecoderInstruction struct {
	Kind      DecoderInstructionKind
	StreamID  uint64
	Increment uint64
}

// AppendSetDynamicTableCapacity emits an encoder stream instruction.
func AppendSetDynamicTableCapacity(dst []byte, capacity uint64) ([]byte, error) {
	return AppendPrefixedInt(dst, 0x20, 5, capacity)
}

// AppendInsertWithNameReference emits an encoder stream instruction. For a
// dynamic name, index is relative to the Insert Count before this instruction.
func AppendInsertWithNameReference(dst []byte, staticName bool, index uint64, value string) ([]byte, error) {
	first := byte(0x80)
	if staticName {
		first = 0xc0
	}
	var err error
	dst, err = AppendPrefixedInt(dst, first, 6, index)
	if err != nil {
		return dst, err
	}
	return EncodeString(dst, value, true)
}

// AppendInsertWithLiteralName emits an encoder stream instruction.
func AppendInsertWithLiteralName(dst []byte, name, value string) ([]byte, error) {
	nameWire := []byte(name)
	huffman := false
	if HuffmanEncodeLength(name) < uint64(len(name)) {
		nameWire = HuffmanEncode(name)
		huffman = true
	}
	first := byte(0x40)
	if huffman {
		first |= 0x20
	}
	var err error
	dst, err = AppendPrefixedInt(dst, first, 5, uint64(len(nameWire)))
	if err != nil {
		return dst, err
	}
	dst = append(dst, nameWire...)
	return EncodeString(dst, value, true)
}

// AppendDuplicate emits an encoder stream instruction. relativeIndex is
// relative to the Insert Count before the duplicated entry is inserted.
func AppendDuplicate(dst []byte, relativeIndex uint64) ([]byte, error) {
	return AppendPrefixedInt(dst, 0, 5, relativeIndex)
}

// DecodeEncoderInstruction parses one encoder stream instruction without
// applying it to a dynamic table.
func DecodeEncoderInstruction(src []byte) (EncoderInstruction, int, error) {
	instruction, n, err := parseEncoderInstruction(src)
	if err != nil {
		return EncoderInstruction{}, 0, err
	}
	out := EncoderInstruction{
		StaticName: instruction.staticName,
		Index:      instruction.index,
		Name:       instruction.name,
		Value:      instruction.value,
		Capacity:   instruction.capacity,
	}
	switch instruction.kind {
	case encoderSetCapacity:
		out.Kind = EncoderSetDynamicTableCapacity
	case encoderInsertNameReference:
		out.Kind = EncoderInsertWithNameReference
	case encoderInsertLiteralName:
		out.Kind = EncoderInsertWithLiteralName
	case encoderDuplicate:
		out.Kind = EncoderDuplicate
	}
	return out, n, nil
}

// AppendSectionAcknowledgment emits a decoder stream instruction.
func AppendSectionAcknowledgment(dst []byte, streamID uint64) ([]byte, error) {
	return AppendPrefixedInt(dst, 0x80, 7, streamID)
}

// AppendStreamCancellation emits a decoder stream instruction.
func AppendStreamCancellation(dst []byte, streamID uint64) ([]byte, error) {
	return AppendPrefixedInt(dst, 0x40, 6, streamID)
}

// AppendInsertCountIncrement emits a decoder stream instruction.
func AppendInsertCountIncrement(dst []byte, increment uint64) ([]byte, error) {
	if increment == 0 {
		return dst, ErrDecoderStreamError
	}
	return AppendPrefixedInt(dst, 0, 6, increment)
}

// DecodeDecoderInstruction parses one decoder stream instruction.
func DecodeDecoderInstruction(src []byte) (DecoderInstruction, int, error) {
	if len(src) == 0 {
		return DecoderInstruction{}, 0, ErrNeedMoreData
	}
	switch {
	case src[0]&0x80 != 0:
		streamID, n, err := DecodePrefixInt(src, 7)
		if err != nil {
			return DecoderInstruction{}, 0, err
		}
		return DecoderInstruction{Kind: DecoderSectionAcknowledgment, StreamID: streamID}, n, nil
	case src[0]&0x40 != 0:
		streamID, n, err := DecodePrefixInt(src, 6)
		if err != nil {
			return DecoderInstruction{}, 0, err
		}
		return DecoderInstruction{Kind: DecoderStreamCancellation, StreamID: streamID}, n, nil
	default:
		increment, n, err := DecodePrefixInt(src, 6)
		if err != nil {
			return DecoderInstruction{}, 0, err
		}
		if increment == 0 {
			return DecoderInstruction{}, 0, ErrDecoderStreamError
		}
		return DecoderInstruction{Kind: DecoderInsertCountIncrement, Increment: increment}, n, nil
	}
}
