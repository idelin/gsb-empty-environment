package txmsg

import (
	"strconv"
)

// messageToHalfRecord renders a prepared message onto the internal half
// topic. Routing metadata travels in reserved headers while application
// headers are preserved verbatim.
func messageToHalfRecord(msg Message, txID string) Record {
	headers := make([]Header, 0, 3+len(msg.Headers))
	headers = append(headers,
		Header{Key: hdrTxID, Value: []byte(txID)},
		Header{Key: hdrTargetTopic, Value: []byte(msg.Topic)},
		Header{Key: hdrTargetPart, Value: []byte(strconv.Itoa(0))},
	)
	headers = append(headers, withoutReservedHeaders(msg.Headers)...)
	return Record{Key: msg.Key, Value: msg.Value, Headers: headers}
}

func halfRecordToMessage(rec Record) (Message, string, bool) {
	txID, ok := header(rec.Headers, hdrTxID)
	if !ok {
		return Message{}, "", false
	}
	topic, ok := header(rec.Headers, hdrTargetTopic)
	if !ok {
		return Message{}, "", false
	}
	msg := Message{
		Topic:   string(topic),
		Key:     rec.Key,
		Value:   rec.Value,
		Headers: withoutReservedHeaders(rec.Headers),
	}
	return msg, string(txID), true
}

// halfEntryToTargetRecord builds the externally visible record published when
// a transaction commits. The txID header gives consumers and auditors a
// provenance link without exposing internal control topics.
func halfEntryToTargetRecord(entry *txEntry) Record {
	headers := make([]Header, 0, 1+len(entry.msg.Headers))
	headers = append(headers, Header{Key: hdrTxID, Value: []byte(entry.txID)})
	headers = append(headers, entry.msg.Headers...)
	return Record{Key: entry.msg.Key, Value: entry.msg.Value, Headers: headers}
}

func withoutReservedHeaders(headers []Header) []Header {
	out := make([]Header, 0, len(headers))
	for _, h := range headers {
		if !isReservedHeader(h.Key) {
			out = append(out, h)
		}
	}
	return out
}

func isReservedHeader(key string) bool {
	switch key {
	case hdrTxID, hdrTargetTopic, hdrTargetPart, hdrTargetOff, hdrHalfOffset,
		hdrReason, hdrAttempts, hdrPartition, hdrOffset, hdrTopic:
		return true
	default:
		return false
	}
}

func itoa64(v int64) string { return strconv.FormatInt(v, 10) }

// targetPartition selects the destination partition of a message. The
// reference implementation publishes to partition zero; storage adapters
// with real partitioners can fork this behavior through their own LogStore
// while the engine keeps all internal metadata partition-agnostic.
func targetPartition(_ Message) int { return 0 }
