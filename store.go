package txengine

import (
	"bytes"
	"errors"
	"fmt"
	"hash/fnv"
	"sort"
	"sync"
)

// KV is a key/value pair returned by a scan.
type KV struct {
	Key   []byte
	Value []byte
}

// MutationOp is the operation performed by a Mutation.
type MutationOp uint8

const (
	MutationPut MutationOp = iota
	MutationDelete
)

// Mutation is one atomic storage operation.
type Mutation struct {
	Op    MutationOp
	CF    ColumnFamily
	Key   []byte
	Value []byte
}

// PutMutation constructs a put mutation.
func PutMutation(cf ColumnFamily, key, value []byte) Mutation {
	return Mutation{Op: MutationPut, CF: cf, Key: key, Value: value}
}

// DeleteMutation constructs a delete mutation.
func DeleteMutation(cf ColumnFamily, key []byte) Mutation {
	return Mutation{Op: MutationDelete, CF: cf, Key: key}
}

// Store is the multi-column-family storage abstraction used by the engine.
//
// Scan returns keys in [start, end), sorted lexicographically.  A nil start or
// end means unbounded in that direction.  Batch must be atomic: either every
// mutation succeeds or none does.  Implementations may shard internally, but an
// implementation used by one Engine must provide linearizable operations.
type Store interface {
	Get(cf ColumnFamily, key []byte) ([]byte, bool, error)
	Put(cf ColumnFamily, key, value []byte) error
	Delete(cf ColumnFamily, key []byte) error
	Scan(cf ColumnFamily, start, end []byte) ([]KV, error)
	Batch(mutations []Mutation) error
}

type shard struct {
	mu   sync.RWMutex
	data map[ColumnFamily]map[string][]byte
}

func newShard() *shard {
	return &shard{data: make(map[ColumnFamily]map[string][]byte)}
}

func (s *shard) get(cf ColumnFamily, key []byte) ([]byte, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	m := s.data[cf]
	if m == nil {
		return nil, false
	}
	v, ok := m[string(key)]
	if !ok {
		return nil, false
	}
	return append([]byte(nil), v...), true
}

func (s *shard) put(cf ColumnFamily, key, value []byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	m := s.data[cf]
	if m == nil {
		m = make(map[string][]byte)
		s.data[cf] = m
	}
	m[string(key)] = append([]byte(nil), value...)
}

func (s *shard) delete(cf ColumnFamily, key []byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if m := s.data[cf]; m != nil {
		delete(m, string(key))
	}
}

func (s *shard) scan(cf ColumnFamily, start, end []byte) []KV {
	s.mu.RLock()
	defer s.mu.RUnlock()
	m := s.data[cf]
	out := make([]KV, 0)
	for key, value := range m {
		kb := []byte(key)
		if start != nil && bytes.Compare(kb, start) < 0 {
			continue
		}
		if end != nil && bytes.Compare(kb, end) >= 0 {
			continue
		}
		out = append(out, KV{Key: append([]byte(nil), kb...), Value: append([]byte(nil), value...)})
	}
	sort.Slice(out, func(i, j int) bool { return bytes.Compare(out[i].Key, out[j].Key) < 0 })
	return out
}

// MemoryStore is a sharded in-memory Store.  It is useful for tests and as the
// default backend of NewEngine.  A single store-wide lock makes multi-shard
// batches atomic.
type MemoryStore struct {
	mu     sync.RWMutex
	shards []*shard
}

// NewMemoryStore creates a store with shardCount shards.  Values less than one
// are treated as one.
func NewMemoryStore(shardCount int) *MemoryStore {
	if shardCount < 1 {
		shardCount = 1
	}
	shards := make([]*shard, shardCount)
	for i := range shards {
		shards[i] = newShard()
	}
	return &MemoryStore{shards: shards}
}

// NewShardedStore is an alias for NewMemoryStore.
func NewShardedStore(shardCount int) *MemoryStore { return NewMemoryStore(shardCount) }

// ShardCount returns the number of physical shards.
func (s *MemoryStore) ShardCount() int { return len(s.shards) }

// ShardForKey returns the shard index used for key.
func (s *MemoryStore) ShardForKey(key []byte) int {
	if len(s.shards) == 1 {
		return 0
	}
	h := fnv.New64a()
	_, _ = h.Write(key)
	return int(h.Sum64() % uint64(len(s.shards)))
}

func (s *MemoryStore) shardFor(key []byte) *shard {
	return s.shards[s.ShardForKey(key)]
}

// Get implements Store.
func (s *MemoryStore) Get(cf ColumnFamily, key []byte) ([]byte, bool, error) {
	if !validCF(cf) {
		return nil, false, fmt.Errorf("txengine: invalid column family %q", cf)
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	v, ok := s.shardFor(key).get(cf, key)
	return v, ok, nil
}

// Put implements Store.
func (s *MemoryStore) Put(cf ColumnFamily, key, value []byte) error {
	return s.Batch([]Mutation{PutMutation(cf, key, value)})
}

// Delete implements Store.
func (s *MemoryStore) Delete(cf ColumnFamily, key []byte) error {
	return s.Batch([]Mutation{DeleteMutation(cf, key)})
}

// Batch implements Store atomically with respect to other MemoryStore calls.
func (s *MemoryStore) Batch(mutations []Mutation) error {
	for _, m := range mutations {
		if !validCF(m.CF) {
			return fmt.Errorf("txengine: invalid column family %q", m.CF)
		}
		if m.Op != MutationPut && m.Op != MutationDelete {
			return errors.New("txengine: invalid mutation operation")
		}
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	for _, m := range mutations {
		sh := s.shardFor(m.Key)
		if m.Op == MutationPut {
			sh.put(m.CF, m.Key, m.Value)
		} else {
			sh.delete(m.CF, m.Key)
		}
	}
	return nil
}

// Scan implements Store.
func (s *MemoryStore) Scan(cf ColumnFamily, start, end []byte) ([]KV, error) {
	if !validCF(cf) {
		return nil, fmt.Errorf("txengine: invalid column family %q", cf)
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	var out []KV
	for _, sh := range s.shards {
		out = append(out, sh.scan(cf, start, end)...)
	}
	sort.Slice(out, func(i, j int) bool { return bytes.Compare(out[i].Key, out[j].Key) < 0 })
	return out, nil
}

// Snapshot copies all column families.  It is primarily a debugging aid and is
// not used on the transaction hot path.
func (s *MemoryStore) Snapshot() map[ColumnFamily]map[string][]byte {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make(map[ColumnFamily]map[string][]byte)
	for _, cf := range []ColumnFamily{CFData, CFLock, CFWrite} {
		out[cf] = make(map[string][]byte)
	}
	for _, sh := range s.shards {
		for cf, m := range sh.scanAll() {
			for key, value := range m {
				out[cf][key] = value
			}
		}
	}
	return out
}

func (s *shard) scanAll() map[ColumnFamily]map[string][]byte {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make(map[ColumnFamily]map[string][]byte)
	for cf, m := range s.data {
		copyMap := make(map[string][]byte, len(m))
		for key, value := range m {
			copyMap[key] = append([]byte(nil), value...)
		}
		out[cf] = copyMap
	}
	return out
}

func validCF(cf ColumnFamily) bool {
	return cf == CFData || cf == CFLock || cf == CFWrite
}
