package qpack

import (
	"bytes"
	"fmt"
	"sort"
)

const (
	defaultMaxFieldSectionSize = 1 << 20
	defaultMaxFields           = 1024
)

// DecoderConfig controls the receiving side of a QPACK connection.
type DecoderConfig struct {
	MaxTableCapacity       uint64
	BlockedStreams         uint64
	MaxFieldSectionSize    uint64
	MaxFields              uint64
	MaxEncoderStreamBuffer uint64
}

// DecodedSection is a field section released from the blocked queue.
type DecodedSection struct {
	StreamID uint64
	Fields   []HeaderField
}

type pendingSection struct {
	block    []byte
	body     []byte
	required uint64
	base     uint64
}

// Decoder is the receiving side of QPACK. It applies encoder stream
// instructions, bounds concurrent blocked streams, and produces decoder stream
// feedback for the peer encoder.
type Decoder struct {
	table          *DynamicTable
	maxBlocked     uint64
	maxSectionSize uint64
	maxFields      uint64
	blocked        map[uint64]pendingSection
	encoderBuf     []byte
	decoderStream  []byte
	maxBuf         uint64
	reportedCount  uint64
	failed         bool
}

// NewDecoder creates a decoder with the settings it will advertise.
func NewDecoder(maxCapacity, maxBlockedStreams uint64) (*Decoder, error) {
	return NewDecoderWithConfig(DecoderConfig{
		MaxTableCapacity: maxCapacity,
		BlockedStreams:   maxBlockedStreams,
	})
}

// NewDecoderWithConfig creates a decoder from an explicit configuration.
func NewDecoderWithConfig(config DecoderConfig) (*Decoder, error) {
	table, err := NewDynamicTable(config.MaxTableCapacity)
	if err != nil {
		return nil, err
	}
	if config.MaxFieldSectionSize == 0 {
		config.MaxFieldSectionSize = defaultMaxFieldSectionSize
	}
	if config.MaxFields == 0 {
		config.MaxFields = defaultMaxFields
	}
	if config.MaxEncoderStreamBuffer == 0 {
		config.MaxEncoderStreamBuffer = defaultMaxFieldSectionSize
	}
	return &Decoder{
		table:          table,
		maxBlocked:     config.BlockedStreams,
		maxSectionSize: config.MaxFieldSectionSize,
		maxFields:      config.MaxFields,
		maxBuf:         config.MaxEncoderStreamBuffer,
		blocked:        make(map[uint64]pendingSection),
	}, nil
}

func (d *Decoder) check() error {
	if d.failed {
		return ErrFatal
	}
	return nil
}

func (d *Decoder) fail(err error) error {
	d.failed = true
	return err
}

// DynamicTable exposes the decoded dynamic table.
func (d *Decoder) DynamicTable() *DynamicTable { return d.table }

// InsertCount is the number of inserts applied from the encoder stream.
func (d *Decoder) InsertCount() uint64 { return d.table.InsertCount() }

// BlockedCount returns the number of streams currently waiting for inserts.
func (d *Decoder) BlockedCount() int { return len(d.blocked) }

// PendingStreams returns blocked stream IDs in ascending order.
func (d *Decoder) PendingStreams() []uint64 {
	ids := make([]uint64, 0, len(d.blocked))
	for id := range d.blocked {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	return ids
}

type encoderInstructionKind uint8

const (
	encoderSetCapacity encoderInstructionKind = iota
	encoderInsertNameReference
	encoderInsertLiteralName
	encoderDuplicate
)

type encoderInstruction struct {
	kind       encoderInstructionKind
	staticName bool
	index      uint64
	name       string
	value      string
	capacity   uint64
}

func parseEncoderInstruction(src []byte) (encoderInstruction, int, error) {
	if len(src) == 0 {
		return encoderInstruction{}, 0, ErrNeedMoreData
	}
	b := src[0]
	switch {
	case b&0x80 != 0:
		staticName := b&0x40 != 0
		index, n, err := DecodePrefixInt(src, 6)
		if err != nil {
			return encoderInstruction{}, 0, err
		}
		value, used, err := DecodeStringToString(src[n:])
		if err != nil {
			return encoderInstruction{}, 0, err
		}
		return encoderInstruction{
			kind:       encoderInsertNameReference,
			staticName: staticName,
			index:      index,
			value:      value,
		}, n + used, nil

	case b&0x40 != 0:
		huffman := b&0x20 != 0
		nameLen, n, err := DecodePrefixInt(src, 5)
		if err != nil {
			return encoderInstruction{}, 0, err
		}
		if nameLen > uint64(len(src)-n) {
			return encoderInstruction{}, 0, ErrNeedMoreData
		}
		nameEnd := n + int(nameLen)
		nameBytes := src[n:nameEnd]
		if huffman {
			nameBytes, err = HuffmanDecode(nameBytes)
			if err != nil {
				return encoderInstruction{}, 0, err
			}
		}
		value, used, err := DecodeStringToString(src[nameEnd:])
		if err != nil {
			return encoderInstruction{}, 0, err
		}
		return encoderInstruction{
			kind:  encoderInsertLiteralName,
			name:  string(nameBytes),
			value: value,
		}, nameEnd + used, nil

	case b&0xe0 == 0x20:
		capacity, n, err := DecodePrefixInt(src, 5)
		if err != nil {
			return encoderInstruction{}, 0, err
		}
		return encoderInstruction{kind: encoderSetCapacity, capacity: capacity}, n, nil

	default:
		index, n, err := DecodePrefixInt(src, 5)
		if err != nil {
			return encoderInstruction{}, 0, err
		}
		return encoderInstruction{kind: encoderDuplicate, index: index}, n, nil
	}
}

// ProcessEncoderStream incrementally consumes encoder stream bytes and returns
// any field sections that became decodable. Processing is serialized per call;
// incomplete instructions remain buffered.
func (d *Decoder) ProcessEncoderStream(data []byte) ([]DecodedSection, error) {
	if err := d.check(); err != nil {
		return nil, err
	}
	if uint64(len(d.encoderBuf))+uint64(len(data)) > d.maxBuf {
		return nil, d.fail(fmt.Errorf("%w: encoder stream buffer limit", ErrEncoderStreamError))
	}
	d.encoderBuf = append(d.encoderBuf, data...)
	for len(d.encoderBuf) > 0 {
		instruction, n, err := parseEncoderInstruction(d.encoderBuf)
		if err == ErrNeedMoreData {
			d.queueInsertCountIncrement()
			return d.releaseReady()
		}
		if err != nil {
			return nil, d.fail(protocolEncoderError(err))
		}
		if err := d.applyEncoderInstruction(instruction); err != nil {
			return nil, d.fail(err)
		}
		d.encoderBuf = d.encoderBuf[n:]
	}
	d.encoderBuf = d.encoderBuf[:0]
	d.queueInsertCountIncrement()
	return d.releaseReady()
}

// DecodeEncoderStream is an alias for ProcessEncoderStream.
func (d *Decoder) DecodeEncoderStream(data []byte) ([]DecodedSection, error) {
	return d.ProcessEncoderStream(data)
}

func (d *Decoder) applyEncoderInstruction(instruction encoderInstruction) error {
	switch instruction.kind {
	case encoderSetCapacity:
		if instruction.capacity > d.table.MaxCapacity() {
			return fmt.Errorf("%w: Set Dynamic Table Capacity exceeds advertised maximum", ErrEncoderStreamError)
		}
		if err := d.table.SetCapacity(instruction.capacity); err != nil {
			return protocolEncoderError(err)
		}
	case encoderInsertNameReference:
		var name string
		if instruction.staticName {
			entry, ok := StaticEntry(instruction.index)
			if !ok {
				return fmt.Errorf("%w: static name index", ErrEncoderStreamError)
			}
			name = entry.Name
		} else {
			entry, ok := d.table.RelativeEntry(d.table.InsertCount(), instruction.index)
			if !ok {
				return fmt.Errorf("%w: dynamic name index", ErrEncoderStreamError)
			}
			name = entry.Name
		}
		if _, err := d.table.Insert(name, instruction.value); err != nil {
			return protocolEncoderError(err)
		}
	case encoderInsertLiteralName:
		if _, err := d.table.Insert(instruction.name, instruction.value); err != nil {
			return protocolEncoderError(err)
		}
	case encoderDuplicate:
		entry, ok := d.table.RelativeEntry(d.table.InsertCount(), instruction.index)
		if !ok {
			return fmt.Errorf("%w: duplicate relative index", ErrEncoderStreamError)
		}
		if _, err := d.table.Insert(entry.Name, entry.Value); err != nil {
			return protocolEncoderError(err)
		}
	default:
		return ErrEncoderStreamError
	}
	return nil
}

func protocolEncoderError(err error) error {
	if err == ErrEncoderStreamError {
		return err
	}
	return fmt.Errorf("%w: %v", ErrEncoderStreamError, err)
}

func (d *Decoder) queueInsertCountIncrement() {
	delta := d.table.InsertCount() - d.reportedCount
	if delta == 0 {
		return
	}
	out, err := AppendInsertCountIncrement(d.decoderStream, delta)
	if err != nil {
		return
	}
	d.decoderStream = out
	d.reportedCount += delta
}

// DecodeFieldSection decodes a complete field section. If Required Insert
// Count is in the future, it registers a blocked stream and returns a
// *BlockedError wrapping ErrBlocked.
func (d *Decoder) DecodeFieldSection(streamID uint64, block []byte) ([]HeaderField, error) {
	if err := d.check(); err != nil {
		return nil, err
	}
	if uint64(len(block)) > d.maxSectionSize {
		return nil, d.fail(ErrHeaderSectionTooLarge)
	}
	if pending, ok := d.blocked[streamID]; ok {
		if !bytes.Equal(pending.block, block) {
			return nil, d.fail(fmt.Errorf("%w: stream replayed with different header block", ErrDecompressionFailed))
		}
		if pending.required > d.table.InsertCount() {
			return nil, &BlockedError{
				StreamID:            streamID,
				RequiredInsertCount: pending.required,
				InsertCount:         d.table.InsertCount(),
			}
		}
		fields, _, err := d.decodeBlock(streamID, pending.body, pending.required, pending.base)
		if err != nil {
			return nil, err
		}
		delete(d.blocked, streamID)
		return fields, nil
	}

	required, base, n, err := DecodeFieldSectionPrefix(block, d.table.InsertCount(), d.table.MaxEntries())
	if err != nil {
		return nil, d.fail(protocolDecompressionError(err))
	}
	if required > d.table.InsertCount() {
		if uint64(len(d.blocked)) >= d.maxBlocked {
			return nil, d.fail(fmt.Errorf("%w: blocked stream limit exceeded", ErrDecompressionFailed))
		}
		saved := append([]byte(nil), block...)
		d.blocked[streamID] = pendingSection{
			block:    saved,
			body:     saved[n:],
			required: required,
			base:     base,
		}
		return nil, &BlockedError{
			StreamID:            streamID,
			RequiredInsertCount: required,
			InsertCount:         d.table.InsertCount(),
		}
	}
	fields, _, err := d.decodeBlock(streamID, block[n:], required, base)
	return fields, err
}

// DecodeBlocked attempts to decode a previously blocked stream. ok is false
// when the stream is not pending; stillBlocked is true when inserts are still
// missing.
func (d *Decoder) DecodeBlocked(streamID uint64) (fields []HeaderField, stillBlocked bool, err error) {
	if err := d.check(); err != nil {
		return nil, false, err
	}
	pending, ok := d.blocked[streamID]
	if !ok {
		return nil, false, nil
	}
	if pending.required > d.table.InsertCount() {
		return nil, true, &BlockedError{
			StreamID:            streamID,
			RequiredInsertCount: pending.required,
			InsertCount:         d.table.InsertCount(),
		}
	}
	fields, _, err = d.decodeBlock(streamID, pending.body, pending.required, pending.base)
	if err != nil {
		return nil, false, err
	}
	delete(d.blocked, streamID)
	return fields, false, nil
}

func (d *Decoder) releaseReady() ([]DecodedSection, error) {
	if len(d.blocked) == 0 {
		return nil, nil
	}
	ids := d.PendingStreams()
	var released []DecodedSection
	for _, streamID := range ids {
		pending := d.blocked[streamID]
		if pending.required > d.table.InsertCount() {
			continue
		}
		fields, _, err := d.decodeBlock(streamID, pending.body, pending.required, pending.base)
		if err != nil {
			return nil, err
		}
		delete(d.blocked, streamID)
		released = append(released, DecodedSection{StreamID: streamID, Fields: fields})
	}
	return released, nil
}

func protocolDecompressionError(err error) error {
	if err == ErrDecompressionFailed {
		return err
	}
	if _, ok := err.(*RequiredInsertCountError); ok {
		return err
	}
	return fmt.Errorf("%w: %v", ErrDecompressionFailed, err)
}

func (d *Decoder) decodeBlock(streamID uint64, body []byte, required, base uint64) ([]HeaderField, bool, error) {
	fields := make([]HeaderField, 0, 8)
	var maxAbsolute uint64
	usedDynamic := false
	pos := 0

	for pos < len(body) {
		if uint64(len(fields)) >= d.maxFields {
			return nil, false, d.fail(ErrTooManyFields)
		}
		b := body[pos]
		var field HeaderField

		switch {
		case b&0x80 != 0:
			index, n, err := DecodePrefixInt(body[pos:], 6)
			if err != nil {
				return nil, false, d.fail(protocolDecompressionError(err))
			}
			if b&0x40 != 0 {
				entry, ok := StaticEntry(index)
				if !ok {
					return nil, false, d.fail(fmt.Errorf("%w: static index %d", ErrDecompressionFailed, index))
				}
				field = entry
			} else {
				entry, ok := d.table.RelativeEntry(base, index)
				if !ok {
					return nil, false, d.fail(fmt.Errorf("%w: dynamic relative index %d", ErrDecompressionFailed, index))
				}
				field = HeaderField{Name: entry.Name, Value: entry.Value}
				usedDynamic = true
				if entry.AbsoluteIndex+1 > maxAbsolute {
					maxAbsolute = entry.AbsoluteIndex + 1
				}
			}
			pos += n

		case b&0x40 != 0:
			neverIndex := b&0x20 != 0
			staticName := b&0x10 != 0
			index, n, err := DecodePrefixInt(body[pos:], 4)
			if err != nil {
				return nil, false, d.fail(protocolDecompressionError(err))
			}
			var name string
			if staticName {
				entry, ok := StaticEntry(index)
				if !ok {
					return nil, false, d.fail(fmt.Errorf("%w: static name index %d", ErrDecompressionFailed, index))
				}
				name = entry.Name
			} else {
				entry, ok := d.table.RelativeEntry(base, index)
				if !ok {
					return nil, false, d.fail(fmt.Errorf("%w: dynamic name index %d", ErrDecompressionFailed, index))
				}
				name = entry.Name
				usedDynamic = true
				if entry.AbsoluteIndex+1 > maxAbsolute {
					maxAbsolute = entry.AbsoluteIndex + 1
				}
			}
			value, used, err := DecodeStringToString(body[pos+n:])
			if err != nil {
				return nil, false, d.fail(protocolDecompressionError(err))
			}
			field = HeaderField{Name: name, Value: value, Sensitive: neverIndex}
			pos += n + used

		case b&0x20 != 0:
			neverIndex := b&0x10 != 0
			huffman := b&0x08 != 0
			nameLen, n, err := DecodePrefixInt(body[pos:], 3)
			if err != nil {
				return nil, false, d.fail(protocolDecompressionError(err))
			}
			if nameLen > uint64(len(body)-(pos+n)) {
				return nil, false, d.fail(ErrDecompressionFailed)
			}
			nameStart := pos + n
			nameEnd := nameStart + int(nameLen)
			nameBytes := body[nameStart:nameEnd]
			if huffman {
				nameBytes, err = HuffmanDecode(nameBytes)
				if err != nil {
					return nil, false, d.fail(protocolDecompressionError(err))
				}
			}
			value, used, err := DecodeStringToString(body[nameEnd:])
			if err != nil {
				return nil, false, d.fail(protocolDecompressionError(err))
			}
			field = HeaderField{Name: string(nameBytes), Value: value, Sensitive: neverIndex}
			pos = nameEnd + used

		case b&0x10 != 0:
			index, n, err := DecodePrefixInt(body[pos:], 4)
			if err != nil {
				return nil, false, d.fail(protocolDecompressionError(err))
			}
			entry, ok := d.table.PostBaseEntry(base, index)
			if !ok {
				return nil, false, d.fail(fmt.Errorf("%w: post-base index %d", ErrDecompressionFailed, index))
			}
			field = HeaderField{Name: entry.Name, Value: entry.Value}
			usedDynamic = true
			if entry.AbsoluteIndex+1 > maxAbsolute {
				maxAbsolute = entry.AbsoluteIndex + 1
			}
			pos += n

		default:
			neverIndex := b&0x08 != 0
			index, n, err := DecodePrefixInt(body[pos:], 3)
			if err != nil {
				return nil, false, d.fail(protocolDecompressionError(err))
			}
			entry, ok := d.table.PostBaseEntry(base, index)
			if !ok {
				return nil, false, d.fail(fmt.Errorf("%w: post-base name index %d", ErrDecompressionFailed, index))
			}
			value, used, err := DecodeStringToString(body[pos+n:])
			if err != nil {
				return nil, false, d.fail(protocolDecompressionError(err))
			}
			field = HeaderField{Name: entry.Name, Value: value, Sensitive: neverIndex}
			usedDynamic = true
			if entry.AbsoluteIndex+1 > maxAbsolute {
				maxAbsolute = entry.AbsoluteIndex + 1
			}
			pos += n + used
		}
		fields = append(fields, field)
	}

	if maxAbsolute != required {
		return nil, false, d.fail(fmt.Errorf(
			"%w: Required Insert Count %d does not match referenced maximum %d",
			ErrDecompressionFailed, required, maxAbsolute,
		))
	}
	if usedDynamic && required == 0 {
		return nil, false, d.fail(ErrDecompressionFailed)
	}
	if usedDynamic {
		ack, err := AppendSectionAcknowledgment(d.decoderStream, streamID)
		if err != nil {
			return nil, false, d.fail(err)
		}
		d.decoderStream = ack
	}
	return fields, usedDynamic, nil
}

// TakeDecoderStreamInstructions returns and clears pending Section
// Acknowledgment, Stream Cancellation, and Insert Count Increment bytes.
func (d *Decoder) TakeDecoderStreamInstructions() []byte {
	if len(d.decoderStream) == 0 {
		return nil
	}
	out := append([]byte(nil), d.decoderStream...)
	d.decoderStream = d.decoderStream[:0]
	return out
}

// TakeDecoderStream is an alias for TakeDecoderStreamInstructions.
func (d *Decoder) TakeDecoderStream() []byte { return d.TakeDecoderStreamInstructions() }

// CancelStream abandons a blocked field section and queues Stream Cancellation.
func (d *Decoder) CancelStream(streamID uint64) error {
	if err := d.check(); err != nil {
		return err
	}
	if _, ok := d.blocked[streamID]; !ok {
		return ErrUnknownStream
	}
	delete(d.blocked, streamID)
	out, err := AppendStreamCancellation(d.decoderStream, streamID)
	if err != nil {
		return d.fail(err)
	}
	d.decoderStream = out
	return nil
}
