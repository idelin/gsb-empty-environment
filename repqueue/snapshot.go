package repqueue

import (
	"encoding/binary"
	"fmt"
	"sort"
)

// snapshotMagic prefixes every snapshot ("RQSS" = Replicated Queue State
// Snapshot). The codec is deliberately canonical: slices keep their semantic
// order and all maps are emitted with sorted keys, so two equivalent states
// produce byte-identical snapshots (bit-equivalent recovery).
var snapshotMagic = [4]byte{'R', 'Q', 'S', 'S'}

const snapshotVersion uint16 = 1

// Snapshot is the deterministic, serializable image of a State at LastIndex.
type Snapshot struct {
	Version       uint16
	LastIndex     uint64
	Mode          Mode
	DeliveryLimit int
	NextRegSeq    uint64
	RRCursorSeq   uint64

	Messages []Message
	Queue    []string
	Inflight []Delivery

	Consumers     []Consumer
	ConsumerOrder []string
	// ConsumerDeliveries preserves per-consumer dispatch order, which is
	// required to reproduce failover requeue ordering after restore.
	ConsumerDeliveries map[string][]string

	DLQ       []DLQItem
	DLQCounts map[string]int
}

// snapEncoder is a small bounds-checked deterministic byte writer.
type snapEncoder struct {
	buf []byte
}

func newSnapEncoder() *snapEncoder {
	return &snapEncoder{buf: make([]byte, 0, 4096)}
}

func (e *snapEncoder) bytesRaw(value []byte) {
	e.u32(uint32(len(value)))
	e.buf = append(e.buf, value...)
}

func (e *snapEncoder) string(value string) { e.bytesRaw([]byte(value)) }

func (e *snapEncoder) u8(value uint8) { e.buf = append(e.buf, value) }

func (e *snapEncoder) u16(value uint16) {
	var scratch [2]byte
	binary.BigEndian.PutUint16(scratch[:], value)
	e.buf = append(e.buf, scratch[:]...)
}

func (e *snapEncoder) u32(value uint32) {
	var scratch [4]byte
	binary.BigEndian.PutUint32(scratch[:], value)
	e.buf = append(e.buf, scratch[:]...)
}

func (e *snapEncoder) u64(value uint64) {
	var scratch [8]byte
	binary.BigEndian.PutUint64(scratch[:], value)
	e.buf = append(e.buf, scratch[:]...)
}

func (e *snapEncoder) i64(value int64) { e.u64(uint64(value)) }

func (e *snapEncoder) stringMap(values map[string]string) {
	keys := make([]string, 0, len(values))
	for key := range values {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	e.u32(uint32(len(keys)))
	for _, key := range keys {
		e.string(key)
		e.string(values[key])
	}
}

func (e *snapEncoder) intCountMap(values map[string]int) {
	keys := make([]string, 0, len(values))
	for key := range values {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	e.u32(uint32(len(keys)))
	for _, key := range keys {
		e.string(key)
		e.u32(uint32(values[key]))
	}
}

// EncodeSnapshot serializes a snapshot into its canonical compact binary form.
func EncodeSnapshot(snapshot *Snapshot) ([]byte, error) {
	if snapshot == nil {
		return nil, fmt.Errorf("%w: nil snapshot", ErrSnapshotCorrupt)
	}
	e := newSnapEncoder()
	e.buf = append(e.buf, snapshotMagic[:]...)
	e.u16(snapshotVersion)
	e.u64(snapshot.LastIndex)
	e.u8(uint8(snapshot.Mode))
	e.i64(int64(snapshot.DeliveryLimit))
	e.u64(snapshot.NextRegSeq)
	e.u64(snapshot.RRCursorSeq)

	e.u32(uint32(len(snapshot.Messages)))
	for _, message := range snapshot.Messages {
		e.string(message.ID)
		e.bytesRaw(message.Body)
		e.stringMap(message.Headers)
		e.u64(message.EnqueueIndex)
		e.u32(uint32(message.DeliveryCount))
	}

	e.u32(uint32(len(snapshot.Queue)))
	for _, id := range snapshot.Queue {
		e.string(id)
	}

	e.u32(uint32(len(snapshot.Inflight)))
	for _, delivery := range snapshot.Inflight {
		e.string(delivery.MessageID)
		e.string(delivery.ConsumerID)
		e.u64(delivery.CheckoutIndex)
		e.u32(uint32(delivery.Attempt))
	}

	e.u32(uint32(len(snapshot.Consumers)))
	for _, consumer := range snapshot.Consumers {
		e.string(consumer.ID)
		e.u64(consumer.RegisterSeq)
		e.u64(consumer.UpIndex)
	}

	deliveryKeys := make([]string, 0, len(snapshot.ConsumerDeliveries))
	for consumerID := range snapshot.ConsumerDeliveries {
		deliveryKeys = append(deliveryKeys, consumerID)
	}
	sort.Strings(deliveryKeys)
	e.u32(uint32(len(deliveryKeys)))
	for _, consumerID := range deliveryKeys {
		e.string(consumerID)
		ids := snapshot.ConsumerDeliveries[consumerID]
		e.u32(uint32(len(ids)))
		for _, id := range ids {
			e.string(id)
		}
	}

	e.u32(uint32(len(snapshot.DLQ)))
	for _, item := range snapshot.DLQ {
		e.string(item.MessageID)
		e.u64(item.MovedIndex)
		e.string(item.Reason)
		e.u32(uint32(item.DeliveryCount))
	}

	e.intCountMap(snapshot.DLQCounts)

	return e.buf, nil
}

// snapDecoder is a bounds-checked binary reader.
type snapDecoder struct {
	data []byte
	off  int
}

func newSnapDecoder(data []byte) *snapDecoder { return &snapDecoder{data: data} }

func (d *snapDecoder) need(n int) error {
	if n < 0 || d.off+n > len(d.data) {
		return fmt.Errorf("%w: truncated at offset %d", ErrSnapshotCorrupt, d.off)
	}
	return nil
}

func (d *snapDecoder) u8() (uint8, error) {
	if err := d.need(1); err != nil {
		return 0, err
	}
	value := d.data[d.off]
	d.off++
	return value, nil
}

func (d *snapDecoder) u16() (uint16, error) {
	if err := d.need(2); err != nil {
		return 0, err
	}
	value := binary.BigEndian.Uint16(d.data[d.off:])
	d.off += 2
	return value, nil
}

func (d *snapDecoder) u32() (uint32, error) {
	if err := d.need(4); err != nil {
		return 0, err
	}
	value := binary.BigEndian.Uint32(d.data[d.off:])
	d.off += 4
	return value, nil
}

func (d *snapDecoder) u64() (uint64, error) {
	if err := d.need(8); err != nil {
		return 0, err
	}
	value := binary.BigEndian.Uint64(d.data[d.off:])
	d.off += 8
	return value, nil
}

func (d *snapDecoder) string() (string, error) {
	length, err := d.u32()
	if err != nil {
		return "", err
	}
	if err := d.need(int(length)); err != nil {
		return "", err
	}
	value := string(d.data[d.off : d.off+int(length)])
	d.off += int(length)
	return value, nil
}

func (d *snapDecoder) bytes() ([]byte, error) {
	length, err := d.u32()
	if err != nil {
		return nil, err
	}
	if err := d.need(int(length)); err != nil {
		return nil, err
	}
	value := append(make([]byte, 0, length), d.data[d.off:d.off+int(length)]...)
	d.off += int(length)
	return value, nil
}

func (d *snapDecoder) stringMap() (map[string]string, error) {
	count, err := d.u32()
	if err != nil {
		return nil, err
	}
	result := make(map[string]string, count)
	for i := uint32(0); i < count; i++ {
		key, err := d.string()
		if err != nil {
			return nil, err
		}
		value, err := d.string()
		if err != nil {
			return nil, err
		}
		result[key] = value
	}
	return result, nil
}

func (d *snapDecoder) intCountMap() (map[string]int, error) {
	count, err := d.u32()
	if err != nil {
		return nil, err
	}
	result := make(map[string]int, count)
	for i := uint32(0); i < count; i++ {
		key, err := d.string()
		if err != nil {
			return nil, err
		}
		value, err := d.u32()
		if err != nil {
			return nil, err
		}
		result[key] = int(value)
	}
	return result, nil
}

// DecodeSnapshot parses a snapshot produced by EncodeSnapshot.
func DecodeSnapshot(data []byte) (*Snapshot, error) {
	d := newSnapDecoder(data)
	if err := d.need(len(snapshotMagic)); err != nil {
		return nil, err
	}
	if string(d.data[:len(snapshotMagic)]) != string(snapshotMagic[:]) {
		return nil, fmt.Errorf("%w: bad magic", ErrSnapshotCorrupt)
	}
	d.off = len(snapshotMagic)

	version, err := d.u16()
	if err != nil {
		return nil, err
	}
	if version != snapshotVersion {
		return nil, fmt.Errorf("%w: unsupported version %d", ErrSnapshotCorrupt, version)
	}

	snapshot := &Snapshot{Version: version}
	if snapshot.LastIndex, err = d.u64(); err != nil {
		return nil, err
	}
	mode, err := d.u8()
	if err != nil {
		return nil, err
	}
	snapshot.Mode = Mode(mode)
	limit, err := d.u64()
	if err != nil {
		return nil, err
	}
	snapshot.DeliveryLimit = int(int64(limit))
	if snapshot.NextRegSeq, err = d.u64(); err != nil {
		return nil, err
	}
	if snapshot.RRCursorSeq, err = d.u64(); err != nil {
		return nil, err
	}

	messageCount, err := d.u32()
	if err != nil {
		return nil, err
	}
	for i := uint32(0); i < messageCount; i++ {
		message := Message{}
		if message.ID, err = d.string(); err != nil {
			return nil, err
		}
		if message.Body, err = d.bytes(); err != nil {
			return nil, err
		}
		if message.Headers, err = d.stringMap(); err != nil {
			return nil, err
		}
		if message.EnqueueIndex, err = d.u64(); err != nil {
			return nil, err
		}
		count, err := d.u32()
		if err != nil {
			return nil, err
		}
		message.DeliveryCount = int(count)
		snapshot.Messages = append(snapshot.Messages, message)
	}

	queueCount, err := d.u32()
	if err != nil {
		return nil, err
	}
	for i := uint32(0); i < queueCount; i++ {
		id, err := d.string()
		if err != nil {
			return nil, err
		}
		snapshot.Queue = append(snapshot.Queue, id)
	}

	inflightCount, err := d.u32()
	if err != nil {
		return nil, err
	}
	for i := uint32(0); i < inflightCount; i++ {
		delivery := Delivery{}
		if delivery.MessageID, err = d.string(); err != nil {
			return nil, err
		}
		if delivery.ConsumerID, err = d.string(); err != nil {
			return nil, err
		}
		if delivery.CheckoutIndex, err = d.u64(); err != nil {
			return nil, err
		}
		attempt, err := d.u32()
		if err != nil {
			return nil, err
		}
		delivery.Attempt = int(attempt)
		snapshot.Inflight = append(snapshot.Inflight, delivery)
	}

	consumerCount, err := d.u32()
	if err != nil {
		return nil, err
	}
	for i := uint32(0); i < consumerCount; i++ {
		consumer := Consumer{}
		if consumer.ID, err = d.string(); err != nil {
			return nil, err
		}
		if consumer.RegisterSeq, err = d.u64(); err != nil {
			return nil, err
		}
		if consumer.UpIndex, err = d.u64(); err != nil {
			return nil, err
		}
		snapshot.Consumers = append(snapshot.Consumers, consumer)
	}

	deliveryMapCount, err := d.u32()
	if err != nil {
		return nil, err
	}
	snapshot.ConsumerDeliveries = make(map[string][]string, deliveryMapCount)
	for i := uint32(0); i < deliveryMapCount; i++ {
		consumerID, err := d.string()
		if err != nil {
			return nil, err
		}
		idCount, err := d.u32()
		if err != nil {
			return nil, err
		}
		ids := make([]string, 0, idCount)
		for j := uint32(0); j < idCount; j++ {
			id, err := d.string()
			if err != nil {
				return nil, err
			}
			ids = append(ids, id)
		}
		snapshot.ConsumerDeliveries[consumerID] = ids
	}

	dlqCount, err := d.u32()
	if err != nil {
		return nil, err
	}
	for i := uint32(0); i < dlqCount; i++ {
		item := DLQItem{}
		if item.MessageID, err = d.string(); err != nil {
			return nil, err
		}
		if item.MovedIndex, err = d.u64(); err != nil {
			return nil, err
		}
		if item.Reason, err = d.string(); err != nil {
			return nil, err
		}
		count, err := d.u32()
		if err != nil {
			return nil, err
		}
		item.DeliveryCount = int(count)
		snapshot.DLQ = append(snapshot.DLQ, item)
	}

	if snapshot.DLQCounts, err = d.intCountMap(); err != nil {
		return nil, err
	}

	if d.off != len(d.data) {
		return nil, fmt.Errorf("%w: %d trailing bytes", ErrSnapshotCorrupt, len(d.data)-d.off)
	}
	return snapshot, nil
}

// RestoreState rebuilds a State from a decoded snapshot. The returned state is
// positioned at Snapshot.LastIndex; callers then replay tail commands with
// larger Index values.
func RestoreState(snapshot *Snapshot) *State {
	state := newState(Config{Mode: snapshot.Mode, DeliveryLimit: snapshot.DeliveryLimit})
	state.appliedIndex = snapshot.LastIndex
	state.nextRegSeq = snapshot.NextRegSeq
	state.rrCursorSeq = snapshot.RRCursorSeq

	for _, message := range snapshot.Messages {
		copied := message.clone()
		state.messages[copied.ID] = &copied
	}
	state.queue = cloneStrings(snapshot.Queue)

	for _, delivery := range snapshot.Inflight {
		state.inflight[delivery.MessageID] = delivery
	}
	for _, consumer := range snapshot.Consumers {
		copied := consumer
		state.consumers[copied.ID] = &copied
	}
	for consumerID, ids := range snapshot.ConsumerDeliveries {
		state.byConsumer[consumerID] = cloneStrings(ids)
	}
	state.dlq = append([]DLQItem(nil), snapshot.DLQ...)
	state.dlqCounts = cloneIntCounts(snapshot.DLQCounts)
	return state
}
