package arrowipc

import (
	"encoding/binary"
	"fmt"
	"math"
)

// fbBuilder is a small backwards FlatBuffers builder. FlatBuffers is built from
// the end of the buffer towards the front; child objects are created before
// their parents and referenced with forward unsigned offsets.
type fbBuilder struct {
	buf       []byte
	head      int
	minAlign  int
	vtable    []uint16
	objectEnd int
	nested    bool
}

func newFBBuilder() *fbBuilder {
	const initialSize = 1024
	return &fbBuilder{
		buf:      make([]byte, initialSize),
		head:     initialSize,
		minAlign: 1,
	}
}

func (b *fbBuilder) offset() int {
	return len(b.buf) - b.head
}

func (b *fbBuilder) grow() {
	newSize := len(b.buf) * 2
	if newSize == 0 {
		newSize = 1024
	}
	newBuf := make([]byte, newSize)
	copied := len(b.buf) - b.head
	copy(newBuf[newSize-copied:], b.buf[b.head:])
	b.head = newSize - copied
	b.buf = newBuf
}

func (b *fbBuilder) pad(n int) {
	if n < 0 || b.head < n {
		panic("arrowipc: flatbuffer builder underflow")
	}
	b.head -= n
	for i := 0; i < n; i++ {
		b.buf[b.head+i] = 0
	}
}

// prep reserves size bytes and inserts alignment padding. additionalBytes is
// the number of bytes that will be written after the padding.
func (b *fbBuilder) prep(size, additionalBytes int) {
	if size > b.minAlign {
		b.minAlign = size
	}
	alignment := (-(b.offset() + additionalBytes)) & (size - 1)
	for b.head < alignment+size+additionalBytes {
		b.grow()
	}
	b.pad(alignment)
}

func (b *fbBuilder) placeUint8(v uint8) {
	b.head--
	b.buf[b.head] = v
}

func (b *fbBuilder) placeUint16(v uint16) {
	b.head -= 2
	binary.LittleEndian.PutUint16(b.buf[b.head:], v)
}

func (b *fbBuilder) placeUint32(v uint32) {
	b.head -= 4
	binary.LittleEndian.PutUint32(b.buf[b.head:], v)
}

func (b *fbBuilder) placeInt32(v int32) {
	b.head -= 4
	binary.LittleEndian.PutUint32(b.buf[b.head:], uint32(v))
}

func (b *fbBuilder) placeUint64(v uint64) {
	b.head -= 8
	binary.LittleEndian.PutUint64(b.buf[b.head:], v)
}

func (b *fbBuilder) placeInt64(v int64) {
	b.head -= 8
	binary.LittleEndian.PutUint64(b.buf[b.head:], uint64(v))
}

func (b *fbBuilder) prependUint8(v uint8) {
	b.prep(1, 0)
	b.placeUint8(v)
}

func (b *fbBuilder) prependBool(v bool) {
	if v {
		b.prependUint8(1)
	} else {
		b.prependUint8(0)
	}
}

func (b *fbBuilder) prependUint16(v uint16) {
	b.prep(2, 0)
	b.placeUint16(v)
}

func (b *fbBuilder) prependInt16(v int16) {
	b.prependUint16(uint16(v))
}

func (b *fbBuilder) prependInt32(v int32) {
	b.prep(4, 0)
	b.placeInt32(v)
}

func (b *fbBuilder) prependUint32(v uint32) {
	b.prep(4, 0)
	b.placeUint32(v)
}

func (b *fbBuilder) prependInt64(v int64) {
	b.prep(8, 0)
	b.placeInt64(v)
}

// prependUOffset writes an unsigned offset to an already-created object. off
// is an offset value returned by createString/endVector/endObject.
func (b *fbBuilder) prependUOffset(off int) {
	if off <= 0 || off > b.offset() {
		panic("arrowipc: invalid flatbuffer offset")
	}
	b.prep(4, 0)
	b.placeUint32(uint32(b.offset() + 4 - off))
}

func (b *fbBuilder) startObject(numFields int) {
	if b.nested {
		panic("arrowipc: nested flatbuffer object")
	}
	b.nested = true
	b.vtable = make([]uint16, numFields)
	b.objectEnd = b.offset()
}

func (b *fbBuilder) slot(i int) {
	if i < 0 || i >= len(b.vtable) {
		panic("arrowipc: flatbuffer slot out of range")
	}
	b.vtable[i] = uint16(b.offset())
}

func (b *fbBuilder) prependUint8Slot(i int, v, defaultValue uint8) {
	if v != defaultValue {
		b.prependUint8(v)
		b.slot(i)
	}
}

func (b *fbBuilder) prependBoolSlot(i int, v bool) {
	if v {
		b.prependBool(true)
		b.slot(i)
	}
}

func (b *fbBuilder) prependInt16Slot(i int, v int16, defaultValue int16) {
	if v != defaultValue {
		b.prependInt16(v)
		b.slot(i)
	}
}

func (b *fbBuilder) prependInt32Slot(i int, v, defaultValue int32) {
	if v != defaultValue {
		b.prependInt32(v)
		b.slot(i)
	}
}

func (b *fbBuilder) prependInt64Slot(i int, v, defaultValue int64) {
	if v != defaultValue {
		b.prependInt64(v)
		b.slot(i)
	}
}

func (b *fbBuilder) prependUOffsetSlot(i int, off int) {
	if off != 0 {
		b.prependUOffset(off)
		b.slot(i)
	}
}

func (b *fbBuilder) endObject() int {
	if !b.nested {
		panic("arrowipc: endObject without startObject")
	}
	b.nested = false

	b.prependInt32(0)
	objectOffset := b.offset()

	for i := len(b.vtable) - 1; i >= 0; i-- {
		if b.vtable[i] != 0 {
			b.prependUint16(uint16(objectOffset - int(b.vtable[i])))
		} else {
			b.prependUint16(0)
		}
	}
	vtableSize := (len(b.vtable) + 2) * 2
	tableSize := objectOffset - b.objectEnd
	b.prependUint16(uint16(tableSize))
	b.prependUint16(uint16(vtableSize))
	vtableOffset := b.offset()

	tablePos := len(b.buf) - objectOffset
	binary.LittleEndian.PutUint32(b.buf[tablePos:], uint32(vtableOffset-objectOffset))
	return objectOffset
}

func (b *fbBuilder) startVector(elemSize, count, alignment int) {
	if b.nested {
		panic("arrowipc: nested vector")
	}
	b.nested = true
	if elemSize <= 0 || count < 0 || count > math.MaxInt32 {
		panic("arrowipc: invalid vector")
	}
	b.prep(4, elemSize*count)
	b.prep(alignment, elemSize*count)
}

func (b *fbBuilder) endVector(count int) int {
	if !b.nested {
		panic("arrowipc: endVector without startVector")
	}
	b.nested = false
	b.placeUint32(uint32(count))
	return b.offset()
}

func (b *fbBuilder) createString(value string) int {
	b.prep(4, len(value)+1)
	b.head--
	b.buf[b.head] = 0
	b.head -= len(value)
	copy(b.buf[b.head:], value)
	b.placeUint32(uint32(len(value)))
	return b.offset()
}

func (b *fbBuilder) createUOffsetVector(offsets []int) int {
	b.startVector(4, len(offsets), 4)
	for i := len(offsets) - 1; i >= 0; i-- {
		b.prependUOffset(offsets[i])
	}
	return b.endVector(len(offsets))
}

func (b *fbBuilder) createFieldNodeVector(nodes []FieldNode) int {
	b.startVector(16, len(nodes), 8)
	for i := len(nodes) - 1; i >= 0; i-- {
		b.placeInt64(nodes[i].NullCount)
		b.placeInt64(nodes[i].Length)
	}
	return b.endVector(len(nodes))
}

func (b *fbBuilder) createBufferVector(buffers []BufferRegion) int {
	b.startVector(16, len(buffers), 8)
	for i := len(buffers) - 1; i >= 0; i-- {
		b.placeInt64(buffers[i].Length)
		b.placeInt64(buffers[i].Offset)
	}
	return b.endVector(len(buffers))
}

func (b *fbBuilder) finish(root int) []byte {
	if b.nested {
		panic("arrowipc: finish while object is open")
	}
	b.nested = true
	b.prep(b.minAlign, 4)
	b.prependUOffset(root)
	b.nested = false
	return b.buf[b.head:]
}

// fbTable is a bounds-checked view of a FlatBuffers table.
type fbTable struct {
	buf       []byte
	pos       int
	vtablePos int
	vtableLen int
	tableLen  int
}

func openFBTable(buf []byte, pos int) (fbTable, error) {
	if pos < 0 || pos > len(buf)-4 {
		return fbTable{}, fmt.Errorf("%w: table position %d out of bounds", ErrInvalidFrame, pos)
	}
	if pos%4 != 0 {
		return fbTable{}, fmt.Errorf("%w: table position %d is not 4-byte aligned", ErrInvalidFrame, pos)
	}
	soffset := int32(binary.LittleEndian.Uint32(buf[pos:]))
	if soffset <= 0 {
		return fbTable{}, fmt.Errorf("%w: non-positive vtable offset", ErrInvalidFrame)
	}
	vtablePos := pos - int(soffset)
	if vtablePos < 0 || vtablePos > len(buf)-4 {
		return fbTable{}, fmt.Errorf("%w: vtable position out of bounds", ErrInvalidFrame)
	}
	if vtablePos%2 != 0 {
		return fbTable{}, fmt.Errorf("%w: vtable position is not 2-byte aligned", ErrInvalidFrame)
	}
	vtableLen := int(binary.LittleEndian.Uint16(buf[vtablePos:]))
	tableLen := int(binary.LittleEndian.Uint16(buf[vtablePos+2:]))
	if vtableLen < 4 || vtableLen%2 != 0 {
		return fbTable{}, fmt.Errorf("%w: invalid vtable size %d", ErrInvalidFrame, vtableLen)
	}
	if tableLen < 4 {
		return fbTable{}, fmt.Errorf("%w: invalid table size %d", ErrInvalidFrame, tableLen)
	}
	if vtablePos+vtableLen > len(buf) || vtablePos+vtableLen > pos {
		return fbTable{}, fmt.Errorf("%w: vtable exceeds buffer", ErrInvalidFrame)
	}
	if pos+tableLen > len(buf) {
		return fbTable{}, fmt.Errorf("%w: table exceeds buffer", ErrInvalidFrame)
	}
	for entry := 4; entry < vtableLen; entry += 2 {
		offset := int(binary.LittleEndian.Uint16(buf[vtablePos+entry:]))
		if offset != 0 && (offset < 4 || offset >= tableLen) {
			return fbTable{}, fmt.Errorf("%w: vtable field offset %d exceeds table", ErrInvalidFrame, offset)
		}
	}
	return fbTable{
		buf:       buf,
		pos:       pos,
		vtablePos: vtablePos,
		vtableLen: vtableLen,
		tableLen:  tableLen,
	}, nil
}

func openFBRoot(buf []byte) (fbTable, error) {
	if len(buf) < 4 {
		return fbTable{}, fmt.Errorf("%w: flatbuffer shorter than root offset", ErrInvalidFrame)
	}
	off := int(binary.LittleEndian.Uint32(buf))
	if off < 4 || off > len(buf)-4 {
		return fbTable{}, fmt.Errorf("%w: root offset out of bounds", ErrInvalidFrame)
	}
	return openFBTable(buf, off)
}

// field returns the absolute position and width of a present table field.
func (t fbTable) field(slot, width int) (int, bool, error) {
	if slot < 0 {
		return 0, false, fmt.Errorf("%w: negative field slot", ErrInvalidFrame)
	}
	entry := 4 + slot*2
	if entry+2 > t.vtableLen {
		return 0, false, nil
	}
	off := int(binary.LittleEndian.Uint16(t.buf[t.vtablePos+entry:]))
	if off == 0 {
		return 0, false, nil
	}
	if off < 4 || off+width > t.tableLen {
		return 0, false, fmt.Errorf("%w: field %d outside table", ErrInvalidFrame, slot)
	}
	return t.pos + off, true, nil
}

func (t fbTable) uint8(slot int, defaultValue uint8) (uint8, error) {
	pos, ok, err := t.field(slot, 1)
	if err != nil || !ok {
		return defaultValue, err
	}
	return t.buf[pos], nil
}

func (t fbTable) bool(slot int) (bool, error) {
	value, err := t.uint8(slot, 0)
	return value != 0, err
}

func (t fbTable) int16(slot int, defaultValue int16) (int16, error) {
	pos, ok, err := t.field(slot, 2)
	if err != nil || !ok {
		return defaultValue, err
	}
	return int16(binary.LittleEndian.Uint16(t.buf[pos:])), nil
}

func (t fbTable) int32(slot int, defaultValue int32) (int32, error) {
	pos, ok, err := t.field(slot, 4)
	if err != nil || !ok {
		return defaultValue, err
	}
	return int32(binary.LittleEndian.Uint32(t.buf[pos:])), nil
}

func (t fbTable) int64(slot int, defaultValue int64) (int64, error) {
	pos, ok, err := t.field(slot, 8)
	if err != nil || !ok {
		return defaultValue, err
	}
	return int64(binary.LittleEndian.Uint64(t.buf[pos:])), nil
}

func (t fbTable) uoffset(slot int) (int, bool, error) {
	pos, ok, err := t.field(slot, 4)
	if err != nil || !ok {
		return 0, false, err
	}
	off := int(binary.LittleEndian.Uint32(t.buf[pos:]))
	if off == 0 {
		return 0, false, fmt.Errorf("%w: zero unsigned offset", ErrInvalidFrame)
	}
	target := pos + off
	if target < pos+4 || target >= len(t.buf) {
		return 0, false, fmt.Errorf("%w: unsigned offset out of bounds", ErrInvalidFrame)
	}
	return target, true, nil
}

func (t fbTable) table(slot int) (fbTable, bool, error) {
	target, ok, err := t.uoffset(slot)
	if err != nil || !ok {
		return fbTable{}, ok, err
	}
	child, err := openFBTable(t.buf, target)
	if err != nil {
		return fbTable{}, false, err
	}
	return child, true, nil
}

func (t fbTable) string(slot int) (string, bool, error) {
	target, ok, err := t.uoffset(slot)
	if err != nil || !ok {
		return "", ok, err
	}
	if target > len(t.buf)-4 {
		return "", false, fmt.Errorf("%w: string length out of bounds", ErrInvalidFrame)
	}
	length := int(binary.LittleEndian.Uint32(t.buf[target:]))
	if length < 0 || length > len(t.buf)-target-4-1 {
		return "", false, fmt.Errorf("%w: string exceeds buffer", ErrInvalidFrame)
	}
	start := target + 4
	if t.buf[start+length] != 0 {
		return "", false, fmt.Errorf("%w: string missing NUL terminator", ErrInvalidFrame)
	}
	value := string(t.buf[start : start+length])
	return value, true, nil
}

// vector returns the first element position and element count.
func (t fbTable) vector(slot, elemSize int) (int, int, bool, error) {
	target, ok, err := t.uoffset(slot)
	if err != nil || !ok {
		return 0, 0, ok, err
	}
	if target > len(t.buf)-4 {
		return 0, 0, false, fmt.Errorf("%w: vector length out of bounds", ErrInvalidFrame)
	}
	alignment := 4
	if elemSize >= 8 {
		alignment = 8
	}
	if (target+4)%alignment != 0 {
		return 0, 0, false, fmt.Errorf("%w: vector elements are misaligned", ErrInvalidFrame)
	}
	count := int(binary.LittleEndian.Uint32(t.buf[target:]))
	if count < 0 || elemSize <= 0 || count > (len(t.buf)-target-4)/elemSize {
		return 0, 0, false, fmt.Errorf("%w: vector exceeds buffer", ErrInvalidFrame)
	}
	return target + 4, count, true, nil
}

func (t fbTable) uoffsetVector(slot int) ([]int, bool, error) {
	start, count, ok, err := t.vector(slot, 4)
	if err != nil || !ok {
		return nil, ok, err
	}
	result := make([]int, count)
	for i := 0; i < count; i++ {
		pos := start + i*4
		off := int(binary.LittleEndian.Uint32(t.buf[pos:]))
		if off == 0 {
			return nil, false, fmt.Errorf("%w: zero vector element offset", ErrInvalidFrame)
		}
		target := pos + off
		if target < pos+4 || target >= len(t.buf) {
			return nil, false, fmt.Errorf("%w: vector element offset out of bounds", ErrInvalidFrame)
		}
		result[i] = target
	}
	return result, true, nil
}

func (t fbTable) structVector(slot, elemSize int) (int, int, bool, error) {
	return t.vector(slot, elemSize)
}
