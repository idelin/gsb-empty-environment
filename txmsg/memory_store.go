package txmsg

import (
	"fmt"
	"sync"
)

type memPartition struct {
	records []Record
}

type memTopic struct {
	partitions map[int]*memPartition
}

// MemoryStore is a concurrency-safe, process-local LogStore implementation.
// It keeps every log in memory and is intended for tests and embedders that
// supply their own durability layer; production deployments can provide any
// LogStore backed by disk.
type MemoryStore struct {
	mu     sync.RWMutex
	topics map[string]*memTopic
}

// NewMemoryStore creates an empty in-memory log store.
func NewMemoryStore() *MemoryStore {
	return &MemoryStore{topics: make(map[string]*memTopic)}
}

func (s *MemoryStore) partition(topic string, partition int) (*memPartition, error) {
	t, ok := s.topics[topic]
	if !ok {
		return nil, fmt.Errorf("txmsg: unknown topic %q", topic)
	}
	p, ok := t.partitions[partition]
	if !ok {
		return nil, fmt.Errorf("txmsg: unknown partition %d of topic %q", partition, topic)
	}
	return p, nil
}

// EnsureTopic registers a topic with partitions [0, partitionCount). It is
// idempotent: re-registering an existing topic with the same partition count
// is a no-op.
func (s *MemoryStore) EnsureTopic(topic string, partitionCount int) error {
	if partitionCount <= 0 {
		return fmt.Errorf("%w: partition count must be positive", ErrInvalidConfig)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	t, ok := s.topics[topic]
	if !ok {
		t = &memTopic{partitions: make(map[int]*memPartition, partitionCount)}
		for i := 0; i < partitionCount; i++ {
			t.partitions[i] = &memPartition{}
		}
		s.topics[topic] = t
		return nil
	}
	if len(t.partitions) != partitionCount {
		return fmt.Errorf("%w: topic %q already exists with %d partitions",
			ErrInvalidConfig, topic, len(t.partitions))
	}
	return nil
}

// Append stores all records atomically and returns the offset of the first
// appended record.
func (s *MemoryStore) Append(topic string, partition int, records []Record) (int64, error) {
	if len(records) == 0 {
		return 0, fmt.Errorf("%w: empty append batch", ErrInvalidMessage)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	p, err := s.partition(topic, partition)
	if err != nil {
		return 0, err
	}
	base := int64(len(p.records))
	stored := make([]Record, len(records))
	for i, rec := range records {
		stored[i] = cloneRecord(rec)
	}
	p.records = append(p.records, stored...)
	return base, nil
}

// AppendMulti appends all batches under a single store-wide lock, giving
// callers cross-topic, cross-partition atomicity.
func (s *MemoryStore) AppendMulti(entries []AppendEntry) error {
	if len(entries) == 0 {
		return fmt.Errorf("%w: empty multi-append", ErrInvalidMessage)
	}
	s.mu.Lock()
	defer s.mu.Unlock()

	parts := make([]*memPartition, len(entries))
	for i, entry := range entries {
		if len(entry.Records) == 0 {
			return fmt.Errorf("%w: empty append batch", ErrInvalidMessage)
		}
		p, err := s.partition(entry.Topic, entry.Partition)
		if err != nil {
			return err
		}
		parts[i] = p
	}
	for i, entry := range entries {
		for _, rec := range entry.Records {
			parts[i].records = append(parts[i].records, cloneRecord(rec))
		}
	}
	return nil
}

// Read returns up to maxRecords records starting at offset. Reaching the tail
// of the log is not an error; the returned batch simply contains fewer
// records.
func (s *MemoryStore) Read(topic string, partition int, offset int64, maxRecords int) (ReadBatch, error) {
	if offset < 0 || maxRecords <= 0 {
		return ReadBatch{}, fmt.Errorf("%w: invalid read arguments", ErrInvalidConfig)
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	p, err := s.partition(topic, partition)
	if err != nil {
		return ReadBatch{}, err
	}
	batch := ReadBatch{BaseOffset: offset}
	if offset >= int64(len(p.records)) {
		batch.NextOffset = offset
		return batch, nil
	}
	end := int(offset) + maxRecords
	if end > len(p.records) {
		end = len(p.records)
	}
	batch.Records = make([]Record, end-int(offset))
	for i := int(offset); i < end; i++ {
		batch.Records[i-int(offset)] = cloneRecord(p.records[i])
	}
	batch.NextOffset = int64(end)
	return batch, nil
}

// TopicOffsets reports the current log-end offset of every partition of a
// topic. It is a convenience helper for tests and administrative tooling.
func (s *MemoryStore) TopicOffsets(topic string, partitionCount int) ([]int64, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]int64, partitionCount)
	for i := 0; i < partitionCount; i++ {
		p, err := s.partition(topic, i)
		if err != nil {
			return nil, err
		}
		out[i] = int64(len(p.records))
	}
	return out, nil
}

func cloneRecord(rec Record) Record {
	clone := Record{
		Key:     append([]byte(nil), rec.Key...),
		Value:   append([]byte(nil), rec.Value...),
		Headers: make([]Header, len(rec.Headers)),
	}
	for i, h := range rec.Headers {
		clone.Headers[i] = Header{Key: h.Key, Value: append([]byte(nil), h.Value...)}
	}
	return clone
}
