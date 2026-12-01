package txmsg

import "strconv"

// DLQMessage is a dead-letter record with full provenance back to the
// original topic partition and offset that failed.
type DLQMessage struct {
	// OriginalTopic is the topic the message was consumed from.
	OriginalTopic string
	// OriginalPartition is the source partition.
	OriginalPartition int
	// OriginalOffset is the source offset.
	OriginalOffset int64
	// Attempts is the number of delivery attempts that failed.
	Attempts int
	// Reason is the last NACK failure reason.
	Reason string
	// Key, Value and Headers reproduce the original record.
	Key     []byte
	Value   []byte
	Headers []Header
}

func dlqToRecord(m DLQMessage) Record {
	headers := make([]Header, 0, 5+len(m.Headers))
	headers = append(headers,
		Header{Key: hdrTopic, Value: []byte(m.OriginalTopic)},
		Header{Key: hdrPartition, Value: []byte(strconv.Itoa(m.OriginalPartition))},
		Header{Key: hdrOffset, Value: []byte(itoa64(m.OriginalOffset))},
		Header{Key: hdrAttempts, Value: []byte(strconv.Itoa(m.Attempts))},
		Header{Key: hdrReason, Value: []byte(m.Reason)},
	)
	headers = append(headers, m.Headers...)
	return Record{Key: m.Key, Value: m.Value, Headers: headers}
}

// recordToDLQMessage parses a record read from DLQTopic.
func recordToDLQMessage(rec Record) (DLQMessage, bool) {
	topic, ok := header(rec.Headers, hdrTopic)
	if !ok {
		return DLQMessage{}, false
	}
	partRaw, ok := header(rec.Headers, hdrPartition)
	if !ok {
		return DLQMessage{}, false
	}
	offRaw, ok := header(rec.Headers, hdrOffset)
	if !ok {
		return DLQMessage{}, false
	}
	part, err := strconv.Atoi(string(partRaw))
	if err != nil {
		return DLQMessage{}, false
	}
	off, err := strconv.ParseInt(string(offRaw), 10, 64)
	if err != nil {
		return DLQMessage{}, false
	}
	attempts := 0
	if raw, ok := header(rec.Headers, hdrAttempts); ok {
		attempts, _ = strconv.Atoi(string(raw))
	}
	reason := ""
	if raw, ok := header(rec.Headers, hdrReason); ok {
		reason = string(raw)
	}
	return DLQMessage{
		OriginalTopic:     string(topic),
		OriginalPartition: part,
		OriginalOffset:    off,
		Attempts:          attempts,
		Reason:            reason,
		Key:               rec.Key,
		Value:             rec.Value,
		Headers:           withoutReservedHeaders(rec.Headers),
	}, true
}

// ReadDLQ scans the dead-letter topic and returns every DLQ message in
// append order.
func ReadDLQ(store LogStore) ([]DLQMessage, error) {
	recs, err := readAll(store, DLQTopic, 0)
	if err != nil {
		return nil, err
	}
	out := make([]DLQMessage, 0, len(recs))
	for _, rec := range recs {
		msg, ok := recordToDLQMessage(rec)
		if !ok {
			return nil, ErrCorruptDLQRecord
		}
		out = append(out, msg)
	}
	return out, nil
}
