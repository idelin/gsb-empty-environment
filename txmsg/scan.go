package txmsg

// readAll drains a topic partition from offset zero and returns every record
// in append order. It is used during recovery, where logs are expected to be
// bounded by the engine's own retention.
func readAll(store LogStore, topic string, partition int) ([]Record, error) {
	return readAllFrom(store, topic, partition, 0)
}

// readAllFrom drains a partition starting at the given offset.
func readAllFrom(store LogStore, topic string, partition int, startOffset int64) ([]Record, error) {
	const pageSize = 256
	var out []Record
	offset := startOffset
	for {
		batch, err := store.Read(topic, partition, offset, pageSize)
		if err != nil {
			return nil, err
		}
		out = append(out, batch.Records...)
		if len(batch.Records) == 0 || batch.NextOffset == offset {
			return out, nil
		}
		offset = batch.NextOffset
	}
}
