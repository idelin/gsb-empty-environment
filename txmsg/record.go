package txmsg

import (
	"encoding/binary"
	"errors"
)

// Header is an ordered key/value pair attached to a log record. Records use
// headers rather than map fields so that wire order stays deterministic and
// duplicate keys remain representable.
type Header struct {
	Key   string
	Value []byte
}

// Record is one immutable entry in a LogStore partition. Key is optional and
// may be used by storage implementations for routing or compaction.
type Record struct {
	Key     []byte
	Value   []byte
	Headers []Header
}

// ReadBatch is a page of records read from a log partition.
type ReadBatch struct {
	Records []Record
	// BaseOffset is the offset of Records[0] within its partition.
	BaseOffset int64
	// NextOffset is the offset that a subsequent Read should start from.
	NextOffset int64
}

// LogStore is the persistence abstraction underpinning the engine. An
// implementation must satisfy the following contracts:
//
//   - Append atomically appends the full batch; either every record becomes
//     visible to subsequent Read calls, or none of them does and a non-nil
//     error is returned.
//   - Offsets are dense, monotonically increasing and start at zero.
//   - Records are readable in full before Append returns.
//   - A durable implementation must flush each Append before returning.
type LogStore interface {
	Append(topic string, partition int, records []Record) (baseOffset int64, err error)
	Read(topic string, partition int, offset int64, maxRecords int) (ReadBatch, error)
	// AppendMulti atomically appends every entry batch across potentially
	// different topics and partitions. Either all entries become visible (in
	// order) or none of them does. The engine relies on this guarantee to
	// bind a target delivery to its commit marker.
	AppendMulti(entries []AppendEntry) error
}

// AppendEntry is one topic/partition batch inside an AppendMulti call.
type AppendEntry struct {
	Topic     string
	Partition int
	Records   []Record
}

// Internal topics used by the engine. They carry the reserved prefix
// "__txmsg_" and must never be used by application code as target topics.
const (
	// HalfTopic stores prepared half-messages and is invisible to consumers.
	HalfTopic = "__txmsg_half"
	// StateTopic stores terminal state events (commit/rollback/delivered).
	StateTopic = "__txmsg_state"
	// DLQTopic receives messages that exhausted their retry ladder.
	DLQTopic = "__txmsg_dlq"
	// OffsetTopic stores per-partition consumer commit marks.
	OffsetTopic = "__txmsg_offsets"
)

// Reserved header keys carried on internal records.
const (
	hdrTxID        = "txmsg.txid"
	hdrTargetTopic = "txmsg.target_topic"
	hdrTargetPart  = "txmsg.target_partition"
	hdrTargetOff   = "txmsg.target_offset"
	hdrHalfOffset  = "txmsg.half_offset"
	hdrReason      = "txmsg.reason"
	hdrAttempts    = "txmsg.attempts"
	hdrPartition   = "txmsg.partition"
	hdrOffset      = "txmsg.offset"
	hdrTopic       = "txmsg.topic"
)

// State event kinds stored in StateTopic.
const (
	stateCommit    byte = 1
	stateRollback  byte = 2
	stateDelivered byte = 3
)

// encodeEnvelope serializes a state event:
//
//	version(1) | kind(1) | txIDLen(2) txID | payloadLen(4) payload
func encodeEnvelope(kind byte, txID string, payload []byte) []byte {
	out := make([]byte, 0, 8+len(txID)+len(payload))
	out = append(out, 1, kind)
	out = binary.BigEndian.AppendUint16(out, uint16(len(txID)))
	out = append(out, txID...)
	out = binary.BigEndian.AppendUint32(out, uint32(len(payload)))
	out = append(out, payload...)
	return out
}

type envelope struct {
	kind    byte
	txID    string
	payload []byte
}

func decodeEnvelope(buf []byte) (envelope, error) {
	if len(buf) < 2 || buf[0] != 1 {
		return envelope{}, errors.New("txmsg: unsupported state envelope version")
	}
	pos := 2
	if len(buf) < pos+2 {
		return envelope{}, errors.New("txmsg: truncated state envelope")
	}
	idLen := int(binary.BigEndian.Uint16(buf[pos : pos+2]))
	pos += 2
	if len(buf) < pos+idLen+4 {
		return envelope{}, errors.New("txmsg: truncated state envelope")
	}
	env := envelope{kind: buf[1], txID: string(buf[pos : pos+idLen])}
	pos += idLen
	payloadLen := int(binary.BigEndian.Uint32(buf[pos : pos+4]))
	pos += 4
	if len(buf) < pos+payloadLen {
		return envelope{}, errors.New("txmsg: truncated state envelope")
	}
	env.payload = buf[pos : pos+payloadLen]
	return env, nil
}

func encodeInt64(v int64) []byte {
	return binary.BigEndian.AppendUint64(nil, uint64(v))
}

func decodeInt64(buf []byte) (int64, error) {
	if len(buf) < 8 {
		return 0, errors.New("txmsg: short integer encoding")
	}
	return int64(binary.BigEndian.Uint64(buf)), nil
}

func header(headers []Header, key string) ([]byte, bool) {
	for i := range headers {
		if headers[i].Key == key {
			return headers[i].Value, true
		}
	}
	return nil, false
}
