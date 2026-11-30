package qpack

import "fmt"

// EncoderConfig controls the local encoder state machine.
type EncoderConfig struct {
	MaxTableCapacity      uint64
	BlockedStreams        uint64
	MaxDecoderStreamBytes uint64
}

// Encoder is the sending side of QPACK. It maintains the dynamic table that is
// mirrored by peer decoder instructions and pins every entry referenced by an
// unacknowledged field section.
type Encoder struct {
	table         *DynamicTable
	maxBlocked    uint64
	knownReceived uint64
	refs          map[uint64]map[uint64]struct{}
	entryRefs     map[uint64]uint64
	decoderBuf    []byte
	maxBuf        uint64
	failed        bool
}

// NewEncoder creates an encoder with the configured maximum dynamic table
// capacity. The active capacity starts at zero.
func NewEncoder(maxCapacity, maxBlockedStreams uint64) (*Encoder, error) {
	return NewEncoderWithConfig(EncoderConfig{
		MaxTableCapacity: maxCapacity,
		BlockedStreams:   maxBlockedStreams,
	})
}

// NewEncoderWithConfig creates an encoder from an explicit configuration.
func NewEncoderWithConfig(config EncoderConfig) (*Encoder, error) {
	table, err := NewDynamicTable(config.MaxTableCapacity)
	if err != nil {
		return nil, err
	}
	if config.MaxDecoderStreamBytes == 0 {
		config.MaxDecoderStreamBytes = 64 << 10
	}
	e := &Encoder{
		table:      table,
		maxBlocked: config.BlockedStreams,
		refs:       make(map[uint64]map[uint64]struct{}),
		entryRefs:  make(map[uint64]uint64),
		maxBuf:     config.MaxDecoderStreamBytes,
	}
	table.setCanEvict(func(absoluteIndex uint64) bool {
		return e.entryRefs[absoluteIndex] == 0
	})
	return e, nil
}

func (e *Encoder) check() error {
	if e.failed {
		return ErrFatal
	}
	return nil
}

func (e *Encoder) fail(err error) error {
	e.failed = true
	return err
}

// DynamicTable exposes the current local mirror table.
func (e *Encoder) DynamicTable() *DynamicTable { return e.table }

// InsertCount is the local encoder insertion count.
func (e *Encoder) InsertCount() uint64 { return e.table.InsertCount() }

// KnownReceivedCount is the insertion count acknowledged by decoder stream
// Insert Count Increment instructions.
func (e *Encoder) KnownReceivedCount() uint64 { return e.knownReceived }

// PendingStreams returns the number of unacknowledged field sections that
// reference at least one dynamic table entry.
func (e *Encoder) PendingStreams() int { return len(e.refs) }

// ReferenceCount returns the number of unacknowledged streams pinning an
// absolute dynamic table index.
func (e *Encoder) ReferenceCount(absoluteIndex uint64) uint64 {
	return e.entryRefs[absoluteIndex]
}

// SetDynamicTableCapacity changes local capacity and returns the corresponding
// encoder stream instruction. Blocked eviction leaves both table and output
// untouched.
func (e *Encoder) SetDynamicTableCapacity(capacity uint64) ([]byte, error) {
	if err := e.check(); err != nil {
		return nil, err
	}
	if capacity > e.table.MaxCapacity() {
		return nil, ErrTableCapacity
	}
	if err := e.table.SetCapacity(capacity); err != nil {
		return nil, err
	}
	out, err := AppendSetDynamicTableCapacity(nil, capacity)
	if err != nil {
		return nil, e.fail(err)
	}
	return out, nil
}

// SetCapacity is an alias for SetDynamicTableCapacity.
func (e *Encoder) SetCapacity(capacity uint64) ([]byte, error) {
	return e.SetDynamicTableCapacity(capacity)
}

// Insert inserts a field using the literal-name encoder instruction.
func (e *Encoder) Insert(name, value string) ([]byte, error) {
	return e.InsertWithLiteralName(name, value)
}

// InsertWithLiteralName emits Insert With Literal Name.
func (e *Encoder) InsertWithLiteralName(name, value string) ([]byte, error) {
	if err := e.check(); err != nil {
		return nil, err
	}
	if _, err := e.table.Insert(name, value); err != nil {
		return nil, err
	}
	out, err := AppendInsertWithLiteralName(nil, name, value)
	if err != nil {
		return nil, e.fail(err)
	}
	return out, nil
}

// InsertWithNameReference emits Insert With Name Reference. Dynamic name
// indices are relative to the Insert Count before this insertion.
func (e *Encoder) InsertWithNameReference(staticName bool, index uint64, value string) ([]byte, error) {
	if err := e.check(); err != nil {
		return nil, err
	}
	var name string
	if staticName {
		entry, ok := StaticEntry(index)
		if !ok {
			return nil, ErrInvalidIndex
		}
		name = entry.Name
	} else {
		entry, ok := e.table.RelativeEntry(e.table.InsertCount(), index)
		if !ok {
			return nil, ErrInvalidIndex
		}
		name = entry.Name
	}
	if _, err := e.table.Insert(name, value); err != nil {
		return nil, err
	}
	out, err := AppendInsertWithNameReference(nil, staticName, index, value)
	if err != nil {
		return nil, e.fail(err)
	}
	return out, nil
}

// Duplicate duplicates a dynamic entry by relative index (0 is newest).
func (e *Encoder) Duplicate(relativeIndex uint64) ([]byte, error) {
	if err := e.check(); err != nil {
		return nil, err
	}
	entry, ok := e.table.RelativeEntry(e.table.InsertCount(), relativeIndex)
	if !ok {
		return nil, ErrInvalidIndex
	}
	if _, err := e.table.Insert(entry.Name, entry.Value); err != nil {
		return nil, err
	}
	out, err := AppendDuplicate(nil, relativeIndex)
	if err != nil {
		return nil, e.fail(err)
	}
	return out, nil
}

// EncodeFieldSection emits a complete field section and pins all referenced
// dynamic entries until Section Acknowledgment or Stream Cancellation.
func (e *Encoder) EncodeFieldSection(streamID uint64, fields []HeaderField) ([]byte, error) {
	if err := e.check(); err != nil {
		return nil, err
	}
	if _, exists := e.refs[streamID]; exists {
		return nil, ErrStreamAlreadyOpen
	}

	analyzed := make([]analyzedField, len(fields))
	references := make(map[uint64]struct{})
	var required uint64
	for i, field := range fields {
		item, requiredIndex := analyzeField(field, e.table)
		analyzed[i] = item
		if requiredIndex > required {
			required = requiredIndex
		}
		if item.encoding == fieldDynamicIndexed || item.encoding == fieldLiteralDynamicName {
			references[item.absolute] = struct{}{}
		}
	}

	base := required
	prefix, err := EncodeFieldSectionPrefix(nil, required, base, e.table.InsertCount(), e.table.MaxEntries())
	if err != nil {
		return nil, err
	}
	out := prefix
	for _, item := range analyzed {
		out, err = appendAnalyzedField(out, item, base)
		if err != nil {
			return nil, err
		}
	}

	if len(references) > 0 {
		e.refs[streamID] = references
		for absolute := range references {
			e.entryRefs[absolute]++
		}
	}
	return out, nil
}

// HandleDecoderStream incrementally applies decoder stream instructions.
func (e *Encoder) HandleDecoderStream(data []byte) error {
	if err := e.check(); err != nil {
		return err
	}
	if uint64(len(e.decoderBuf))+uint64(len(data)) > e.maxBuf {
		return e.fail(fmt.Errorf("%w: decoder stream buffer limit", ErrDecoderStreamError))
	}
	e.decoderBuf = append(e.decoderBuf, data...)
	for len(e.decoderBuf) > 0 {
		op, n, err := DecodeDecoderInstruction(e.decoderBuf)
		if err == ErrNeedMoreData {
			return nil
		}
		if err != nil {
			return e.fail(err)
		}
		if err := e.applyDecoderInstruction(op); err != nil {
			return e.fail(err)
		}
		e.decoderBuf = e.decoderBuf[n:]
	}
	e.decoderBuf = e.decoderBuf[:0]
	return nil
}

func (e *Encoder) applyDecoderInstruction(op DecoderInstruction) error {
	switch op.Kind {
	case DecoderSectionAcknowledgment:
		if _, ok := e.refs[op.StreamID]; !ok {
			return fmt.Errorf("%w: section ack for stream %d", ErrDecoderStreamError, op.StreamID)
		}
		e.releaseStream(op.StreamID)
	case DecoderStreamCancellation:
		if _, ok := e.refs[op.StreamID]; !ok {
			return fmt.Errorf("%w: cancellation for stream %d", ErrDecoderStreamError, op.StreamID)
		}
		e.releaseStream(op.StreamID)
	case DecoderInsertCountIncrement:
		if op.Increment == 0 {
			return ErrDecoderStreamError
		}
		next, ok := addOK(e.knownReceived, op.Increment)
		if !ok || next > e.table.InsertCount() {
			return fmt.Errorf("%w: increment exceeds insert count", ErrDecoderStreamError)
		}
		e.knownReceived = next
	default:
		return ErrDecoderStreamError
	}
	return nil
}

func (e *Encoder) releaseStream(streamID uint64) {
	for absolute := range e.refs[streamID] {
		if count := e.entryRefs[absolute]; count > 1 {
			e.entryRefs[absolute] = count - 1
		} else {
			delete(e.entryRefs, absolute)
		}
	}
	delete(e.refs, streamID)
}

// AcknowledgeSection releases a stream's references locally. This is useful
// when embedding the encoder without a peer decoder stream.
func (e *Encoder) AcknowledgeSection(streamID uint64) error {
	if err := e.check(); err != nil {
		return err
	}
	if _, ok := e.refs[streamID]; !ok {
		return ErrUnknownStream
	}
	e.releaseStream(streamID)
	return nil
}

// CancelStream releases a stream's references locally.
func (e *Encoder) CancelStream(streamID uint64) error {
	return e.AcknowledgeSection(streamID)
}
