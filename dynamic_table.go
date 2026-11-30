package qpack

import "math"

const (
	// EntryOverhead is the fixed per-entry cost mandated by RFC 9204.
	EntryOverhead uint64 = 32

	// MaxDynamicTableCapacity is a defensive host limit. It is far above any
	// practical HTTP/3 setting while preventing arithmetic and memory abuse.
	MaxDynamicTableCapacity uint64 = 1 << 30
)

// DynamicEntry is an immutable snapshot of one FIFO dynamic table entry.
type DynamicEntry struct {
	Name          string
	Value         string
	AbsoluteIndex uint64
	Size          uint64
}

// DynamicTable is the RFC 9204 FIFO dynamic table. Entries are stored from
// oldest to newest; AbsoluteIndex is stable across eviction.
type DynamicTable struct {
	maxCapacity uint64
	capacity    uint64
	size        uint64
	insertCount uint64
	entries     []DynamicEntry
	canEvict    func(absoluteIndex uint64) bool
}

// EntrySize returns name length + value length + 32.
func EntrySize(name, value string) (uint64, error) {
	size, ok := addOK(uint64(len(name)), uint64(len(value)))
	if !ok {
		return 0, ErrIntegerOverflow
	}
	size, ok = addOK(size, EntryOverhead)
	if !ok {
		return 0, ErrIntegerOverflow
	}
	return size, nil
}

// NewDynamicTable creates a table with the given maximum capacity. Its active
// capacity starts at zero, as required for a QPACK connection.
func NewDynamicTable(maxCapacity uint64) (*DynamicTable, error) {
	if maxCapacity > MaxDynamicTableCapacity {
		return nil, ErrTableCapacity
	}
	return &DynamicTable{maxCapacity: maxCapacity}, nil
}

func (t *DynamicTable) MaxCapacity() uint64 { return t.maxCapacity }
func (t *DynamicTable) Capacity() uint64    { return t.capacity }
func (t *DynamicTable) Size() uint64        { return t.size }
func (t *DynamicTable) InsertCount() uint64 { return t.insertCount }
func (t *DynamicTable) Len() int            { return len(t.entries) }

// MaxEntries is the maximum number of dynamic table entries, used by the
// Required Insert Count wrap calculation.
func (t *DynamicTable) MaxEntries() uint64 { return t.maxCapacity / EntryOverhead }

// SetCapacity changes the active capacity and evicts entries from the oldest
// end. The table is unchanged on error.
func (t *DynamicTable) SetCapacity(capacity uint64) error {
	if capacity > t.maxCapacity {
		return ErrTableCapacity
	}
	var overflow uint64
	if t.size > capacity {
		overflow = t.size - capacity
	}
	evict, err := t.entriesToEvict(overflow, capacity)
	if err != nil {
		return err
	}
	t.evictN(evict)
	t.capacity = capacity
	return nil
}

// Insert adds a new newest entry. Eviction is atomic: if an entry that must be
// evicted is pinned, Insert returns ErrEvictionBlocked and changes nothing.
func (t *DynamicTable) Insert(name, value string) (DynamicEntry, error) {
	if t.insertCount == ^uint64(0) {
		return DynamicEntry{}, ErrIntegerOverflow
	}
	size, err := EntrySize(name, value)
	if err != nil {
		return DynamicEntry{}, err
	}
	if size > t.capacity {
		return DynamicEntry{}, ErrEntryTooLarge
	}

	newSize, ok := addOK(t.size, size)
	if !ok {
		return DynamicEntry{}, ErrIntegerOverflow
	}
	var overflow uint64
	if newSize > t.capacity {
		overflow = newSize - t.capacity
	}
	evict, err := t.entriesToEvict(overflow, t.capacity)
	if err != nil {
		return DynamicEntry{}, err
	}
	t.evictN(evict)

	entry := DynamicEntry{
		Name:          name,
		Value:         value,
		AbsoluteIndex: t.insertCount,
		Size:          size,
	}
	t.entries = append(t.entries, entry)
	t.size += size
	t.insertCount++
	return entry, nil
}

func (t *DynamicTable) entriesToEvict(overflow, capacity uint64) (int, error) {
	if overflow == 0 {
		return 0, nil
	}
	var freed uint64
	for n := 0; n < len(t.entries); n++ {
		entry := t.entries[n]
		if t.canEvict != nil && !t.canEvict(entry.AbsoluteIndex) {
			return 0, ErrEvictionBlocked
		}
		freed += entry.Size
		if freed >= overflow {
			if t.size-freed > capacity {
				return 0, ErrEntryTooLarge
			}
			return n + 1, nil
		}
	}
	return 0, ErrEvictionBlocked
}

func (t *DynamicTable) evictN(n int) {
	if n <= 0 {
		return
	}
	for i := 0; i < n; i++ {
		t.size -= t.entries[i].Size
	}
	copy(t.entries, t.entries[n:])
	for i := len(t.entries) - n; i < len(t.entries); i++ {
		t.entries[i] = DynamicEntry{}
	}
	t.entries = t.entries[:len(t.entries)-n]
}

func (t *DynamicTable) setCanEvict(fn func(uint64) bool) { t.canEvict = fn }

// AbsoluteEntry resolves an absolute dynamic table index.
func (t *DynamicTable) AbsoluteEntry(absoluteIndex uint64) (DynamicEntry, bool) {
	if absoluteIndex >= t.insertCount || len(t.entries) == 0 {
		return DynamicEntry{}, false
	}
	oldest := t.entries[0].AbsoluteIndex
	if absoluteIndex < oldest {
		return DynamicEntry{}, false
	}
	pos := absoluteIndex - oldest
	if pos >= uint64(len(t.entries)) {
		return DynamicEntry{}, false
	}
	return t.entries[pos], true
}

// RelativeEntry resolves a QPACK relative index (0 is Base-1).
func (t *DynamicTable) RelativeEntry(base, relativeIndex uint64) (DynamicEntry, bool) {
	if base == 0 || relativeIndex >= base {
		return DynamicEntry{}, false
	}
	return t.AbsoluteEntry(base - relativeIndex - 1)
}

// PostBaseEntry resolves a post-base index (Base + index).
func (t *DynamicTable) PostBaseEntry(base, postBaseIndex uint64) (DynamicEntry, bool) {
	absolute, ok := addOK(base, postBaseIndex)
	if !ok {
		return DynamicEntry{}, false
	}
	return t.AbsoluteEntry(absolute)
}

// AbsoluteToRelative converts an absolute index to a relative index for base.
func AbsoluteToRelative(base, absoluteIndex uint64) (uint64, bool) {
	if absoluteIndex >= base {
		return 0, false
	}
	return base - absoluteIndex - 1, true
}

// RelativeToAbsolute converts a relative index for base to an absolute index.
func RelativeToAbsolute(base, relativeIndex uint64) (uint64, bool) {
	if relativeIndex >= base {
		return 0, false
	}
	return base - relativeIndex - 1, true
}

// PostBaseToAbsolute converts a post-base index for base to an absolute index.
func PostBaseToAbsolute(base, postBaseIndex uint64) (uint64, bool) {
	return addOK(base, postBaseIndex)
}

// FindExact returns the newest entry with an exact name/value match.
func (t *DynamicTable) FindExact(name, value string) (DynamicEntry, bool) {
	for i := len(t.entries) - 1; i >= 0; i-- {
		if t.entries[i].Name == name && t.entries[i].Value == value {
			return t.entries[i], true
		}
	}
	return DynamicEntry{}, false
}

// FindName returns the newest entry with a matching name.
func (t *DynamicTable) FindName(name string) (DynamicEntry, bool) {
	for i := len(t.entries) - 1; i >= 0; i-- {
		if t.entries[i].Name == name {
			return t.entries[i], true
		}
	}
	return DynamicEntry{}, false
}

// Entries returns a copy from oldest to newest.
func (t *DynamicTable) Entries() []DynamicEntry {
	return append([]DynamicEntry(nil), t.entries...)
}

// Required Insert Count -----------------------------------------------------

// EncodeRequiredInsertCount implements RFC 9204 Section 4.5.1.1. current is the
// current total Insert Count. maxEntries is maximum table capacity / 32.
func EncodeRequiredInsertCount(required, current, maxEntries uint64) (uint64, error) {
	if required == 0 {
		return 0, nil
	}
	if maxEntries == 0 || maxEntries > math.MaxUint64/2 {
		return 0, &RequiredInsertCountError{Encoded: 0, Current: current, Max: maxEntries}
	}
	fullRange := 2 * maxEntries
	maxValue, ok := addOK(current, maxEntries)
	if !ok || required > maxValue {
		return 0, &RequiredInsertCountError{Encoded: required, Current: current, Max: maxEntries}
	}
	if current >= maxEntries && required <= current-maxEntries {
		return 0, &RequiredInsertCountError{Encoded: required, Current: current, Max: maxEntries}
	}
	encoded := ((required - 1) % fullRange) + 1
	decoded, err := DecodeRequiredInsertCount(encoded, current, maxEntries)
	if err != nil || decoded != required {
		return 0, &RequiredInsertCountError{Encoded: encoded, Current: current, Max: maxEntries}
	}
	return encoded, nil
}

// DecodeRequiredInsertCount resolves the wrap-ambiguous wire value against the
// current Insert Count and rejects values outside the RFC window.
func DecodeRequiredInsertCount(encoded, current, maxEntries uint64) (uint64, error) {
	if encoded == 0 {
		return 0, nil
	}
	if maxEntries == 0 || maxEntries > math.MaxUint64/2 {
		return 0, &RequiredInsertCountError{Encoded: encoded, Current: current, Max: maxEntries}
	}
	fullRange := 2 * maxEntries
	if encoded > fullRange {
		return 0, &RequiredInsertCountError{Encoded: encoded, Current: current, Max: maxEntries}
	}
	maxValue, ok := addOK(current, maxEntries)
	if !ok {
		return 0, &RequiredInsertCountError{Encoded: encoded, Current: current, Max: maxEntries}
	}
	base := (maxValue / fullRange) * fullRange
	required, ok := addOK(base, encoded)
	if !ok {
		return 0, &RequiredInsertCountError{Encoded: encoded, Current: current, Max: maxEntries}
	}
	if required > maxValue {
		if required <= fullRange {
			return 0, &RequiredInsertCountError{Encoded: encoded, Current: current, Max: maxEntries}
		}
		required -= fullRange
	}
	if required == 0 {
		return 0, &RequiredInsertCountError{Encoded: encoded, Current: current, Max: maxEntries}
	}
	if current >= maxEntries && required <= current-maxEntries {
		return 0, &RequiredInsertCountError{Encoded: encoded, Current: current, Max: maxEntries}
	}
	return required, nil
}

// Field section prefix ------------------------------------------------------

// EncodeFieldSectionPrefix appends Required Insert Count and Delta Base.
func EncodeFieldSectionPrefix(dst []byte, required, base, current, maxEntries uint64) ([]byte, error) {
	encodedRIC, err := EncodeRequiredInsertCount(required, current, maxEntries)
	if err != nil {
		return dst, err
	}
	dst, err = AppendPrefixedInt(dst, 0, 8, encodedRIC)
	if err != nil {
		return dst, err
	}
	if required == 0 {
		if base != 0 {
			return dst, ErrDecompressionFailed
		}
		return AppendPrefixedInt(dst, 0, 7, 0)
	}
	if base >= required {
		return AppendPrefixedInt(dst, 0, 7, base-required)
	}
	delta := required - base - 1
	return AppendPrefixedInt(dst, 0x80, 7, delta)
}

// DecodeFieldSectionPrefix parses Required Insert Count and Base. It does not
// inspect the field line body.
func DecodeFieldSectionPrefix(src []byte, current, maxEntries uint64) (required, base uint64, n int, err error) {
	encodedRIC, used, err := DecodePrefixInt(src, 8)
	if err != nil {
		return 0, 0, 0, err
	}
	if len(src) == used {
		return 0, 0, 0, ErrNeedMoreData
	}
	if encodedRIC == 0 && src[0] != 0 {
		return 0, 0, 0, &RequiredInsertCountError{Encoded: encodedRIC, Current: current, Max: maxEntries}
	}
	required, err = DecodeRequiredInsertCount(encodedRIC, current, maxEntries)
	if err != nil {
		return 0, 0, 0, err
	}

	deltaSrc := src[used:]
	delta, deltaLen, err := DecodePrefixInt(deltaSrc, 7)
	if err != nil {
		return 0, 0, 0, err
	}
	n = used + deltaLen
	sign := deltaSrc[0]&0x80 != 0
	if required == 0 {
		if sign || delta != 0 {
			return 0, 0, 0, ErrDecompressionFailed
		}
		return 0, 0, n, nil
	}
	if sign {
		if delta >= required {
			return 0, 0, 0, ErrDecompressionFailed
		}
		base = required - delta - 1
	} else {
		var ok bool
		base, ok = addOK(required, delta)
		if !ok {
			return 0, 0, 0, ErrDecompressionFailed
		}
	}
	return required, base, n, nil
}
