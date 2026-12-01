package partition

// Record is one partition log record. Offset is partition-wide and dense from
// zero. Epoch is the Leader Epoch under which the record was appended.
type Record struct {
	Offset    int64
	Epoch     int32
	Key       []byte
	Value     []byte
	Timestamp int64
}

func (r Record) clone() Record {
	r.Key = append([]byte(nil), r.Key...)
	r.Value = append([]byte(nil), r.Value...)
	return r
}

func cloneRecords(records []Record) []Record {
	out := make([]Record, len(records))
	for i, record := range records {
		out[i] = record.clone()
	}
	return out
}

func recordWireSize(record Record) int {
	return 24 + len(record.Key) + len(record.Value)
}
