package percolator

import (
	"fmt"
	"hash/fnv"
	"sort"
	"sync"
	"time"
)

// Shard is one MVCC region. Lock, Write and Default are independent columns,
// and MaxTS is the largest read timestamp served by this shard.
type Shard struct {
	id ShardID

	mu       sync.RWMutex
	maxTS    uint64
	locks    map[Key]*Lock
	writes   map[Key][]WriteRecord
	defaults map[Key][]byte
}

// NewShard constructs an empty shard.
func NewShard(id ShardID) *Shard {
	return &Shard{
		id:       id,
		locks:    make(map[Key]*Lock),
		writes:   make(map[Key][]WriteRecord),
		defaults: make(map[Key][]byte),
	}
}

// ID returns the shard identifier.
func (sh *Shard) ID() ShardID { return sh.id }

// MaxTS returns the largest timestamp served by a snapshot read on this shard.
func (sh *Shard) MaxTS() uint64 {
	sh.mu.RLock()
	defer sh.mu.RUnlock()
	return sh.maxTS
}

// AdvanceMaxTS monotonically advances max_ts and returns the resulting value.
func (sh *Shard) AdvanceMaxTS(ts uint64) uint64 {
	sh.mu.Lock()
	defer sh.mu.Unlock()
	if ts > sh.maxTS {
		sh.maxTS = ts
	}
	return sh.maxTS
}

// ObserveTS is an alias for AdvanceMaxTS.
func (sh *Shard) ObserveTS(ts uint64) uint64 { return sh.AdvanceMaxTS(ts) }

// GetLock returns a defensive copy of a lock.
func (sh *Shard) GetLock(key Key) (Lock, bool) {
	sh.mu.RLock()
	defer sh.mu.RUnlock()
	lock, ok := sh.locks[key]
	if !ok {
		return Lock{}, false
	}
	return cloneLock(*lock), true
}

// PutLock installs a lock. It is primarily useful for recovery tests and for
// low-level integrations; normal transactions should use Txn.Prewrite.
func (sh *Shard) PutLock(lock Lock) error {
	if lock.Key == "" {
		return fmt.Errorf("%w: empty lock key", ErrInvalidTxn)
	}
	if lock.StartTS == 0 {
		return fmt.Errorf("%w: zero lock start_ts", ErrInvalidTimestamp)
	}
	lock.Primary = canonicalPrimary(lock)
	sh.mu.Lock()
	defer sh.mu.Unlock()
	copied := cloneLock(lock)
	sh.locks[lock.Key] = &copied
	return nil
}

// DeleteLock removes a lock unconditionally.
func (sh *Shard) DeleteLock(key Key) {
	sh.mu.Lock()
	defer sh.mu.Unlock()
	delete(sh.locks, key)
}

// GetWrites returns copies of all write records for a key, ordered by commit_ts.
func (sh *Shard) GetWrites(key Key) []WriteRecord {
	sh.mu.RLock()
	defer sh.mu.RUnlock()
	records := sh.writes[key]
	out := make([]WriteRecord, len(records))
	for i := range records {
		out[i] = cloneWrite(records[i])
	}
	return out
}

// AddWrite inserts a write record without prewrite validation.
func (sh *Shard) AddWrite(key Key, record WriteRecord) {
	sh.mu.Lock()
	defer sh.mu.Unlock()
	sh.appendWriteLocked(key, record)
}

// GetDefault returns the current value from the Default column.
func (sh *Shard) GetDefault(key Key) ([]byte, bool) {
	sh.mu.RLock()
	defer sh.mu.RUnlock()
	value, ok := sh.defaults[key]
	return cloneBytes(value), ok
}

// SetDefault directly updates the Default column.
func (sh *Shard) SetDefault(key Key, value []byte) {
	sh.mu.Lock()
	defer sh.mu.Unlock()
	sh.defaults[key] = cloneBytes(value)
}

// Locks returns all current locks as defensive copies.
func (sh *Shard) Locks() []Lock {
	sh.mu.RLock()
	defer sh.mu.RUnlock()
	out := make([]Lock, 0, len(sh.locks))
	for _, lock := range sh.locks {
		out = append(out, cloneLock(*lock))
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Key < out[j].Key })
	return out
}

// Store owns multiple shards and a stable key-to-shard routing table.
type Store struct {
	mu sync.RWMutex

	shards map[ShardID]*Shard
	order  []ShardID
	pinned map[Key]ShardID
	router func(Key) ShardID
	now    func() time.Time

	resolveMu sync.Map // map[uint64]*sync.Mutex
}

// NewStore creates a store. With no arguments it creates one shard named
// "region-0". Shards are hashed by default; use PinKey or SetRouter for explicit
// placement.
func NewStore(shardIDs ...ShardID) *Store {
	store := &Store{
		shards: make(map[ShardID]*Shard),
		pinned: make(map[Key]ShardID),
		now:    time.Now,
	}
	for _, id := range shardIDs {
		if id != "" {
			store.addShardLocked(id)
		}
	}
	if len(store.shards) == 0 {
		store.addShardLocked("region-0")
	}
	return store
}

// NewShardedStore creates n shards named region-0 through region-(n-1).
func NewShardedStore(n int) *Store {
	if n <= 0 {
		n = 1
	}
	ids := make([]ShardID, 0, n)
	for i := 0; i < n; i++ {
		ids = append(ids, ShardID(fmt.Sprintf("region-%d", i)))
	}
	return NewStore(ids...)
}

func (s *Store) addShardLocked(id ShardID) {
	if _, exists := s.shards[id]; exists {
		return
	}
	s.shards[id] = NewShard(id)
	s.order = append(s.order, id)
	sort.Slice(s.order, func(i, j int) bool { return s.order[i] < s.order[j] })
}

// AddShard adds a shard. Existing key routes remain stable because routes are
// pinned the first time a key is accessed.
func (s *Store) AddShard(id ShardID) error {
	if id == "" {
		return fmt.Errorf("%w: empty shard id", ErrInvalidTxn)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.addShardLocked(id)
	return nil
}

// SetClock injects a clock used for lock TTL checks.
func (s *Store) SetClock(now func() time.Time) {
	if now == nil {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.now = now
}

// SetRouter installs an explicit shard router. The router must return an
// existing shard.
func (s *Store) SetRouter(router func(Key) ShardID) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if router == nil {
		return fmt.Errorf("%w: nil router", ErrInvalidTxn)
	}
	for _, id := range s.pinned {
		if _, ok := s.shards[id]; !ok {
			return fmt.Errorf("%w: pinned key references missing shard %q", ErrInvalidTxn, id)
		}
	}
	s.router = router
	s.pinned = make(map[Key]ShardID)
	return nil
}

// PinKey explicitly places a key in a shard. It fails if the key already has a
// different pinned shard.
func (s *Store) PinKey(key Key, id ShardID) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, ok := s.shards[id]; !ok {
		return fmt.Errorf("%w: unknown shard %q", ErrInvalidTxn, id)
	}
	if existing, ok := s.pinned[key]; ok && existing != id {
		return fmt.Errorf("%w: key %q is already pinned to %q", ErrInvalidTxn, key, existing)
	}
	s.pinned[key] = id
	return nil
}

// Shard returns a shard by ID.
func (s *Store) Shard(id ShardID) (*Shard, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	shard, ok := s.shards[id]
	return shard, ok
}

// ShardForKey returns the shard that owns key, pinning the route if necessary.
func (s *Store) ShardForKey(key Key) *Shard {
	shard, _ := s.shardForKey(key)
	return shard
}

func (s *Store) shardForKey(key Key) (*Shard, ShardID) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.shardForKeyLocked(key)
}

func (s *Store) shardForKeyLocked(key Key) (*Shard, ShardID) {
	if id, ok := s.pinned[key]; ok {
		if shard, found := s.shards[id]; found {
			return shard, id
		}
	}
	var id ShardID
	if s.router != nil {
		id = s.router(key)
		if _, ok := s.shards[id]; !ok {
			id = ""
		}
	}
	if id == "" {
		h := fnv.New64a()
		_, _ = h.Write([]byte(key))
		id = s.order[int(h.Sum64()%uint64(len(s.order)))]
	}
	s.pinned[key] = id
	return s.shards[id], id
}

// Shards returns all shards sorted by ID.
func (s *Store) Shards() []*Shard {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]*Shard, 0, len(s.order))
	for _, id := range s.order {
		out = append(out, s.shards[id])
	}
	return out
}

// ShardIDs returns all shard IDs sorted by ID.
func (s *Store) ShardIDs() []ShardID {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]ShardID, len(s.order))
	copy(out, s.order)
	return out
}

// MaxTS returns the max_ts of one shard.
func (s *Store) MaxTS(id ShardID) (uint64, bool) {
	shard, ok := s.Shard(id)
	if !ok {
		return 0, false
	}
	return shard.MaxTS(), true
}

func (s *Store) nowTime() time.Time {
	s.mu.RLock()
	now := s.now
	s.mu.RUnlock()
	return now()
}

func (s *Store) resolutionMutex(startTS uint64) *sync.Mutex {
	value, _ := s.resolveMu.LoadOrStore(startTS, &sync.Mutex{})
	return value.(*sync.Mutex)
}

func (s *Store) lockShards(shards []*Shard) func() {
	sorted := append([]*Shard(nil), shards...)
	sort.Slice(sorted, func(i, j int) bool { return sorted[i].id < sorted[j].id })
	for _, shard := range sorted {
		shard.mu.Lock()
	}
	return func() {
		for i := len(sorted) - 1; i >= 0; i-- {
			sorted[i].mu.Unlock()
		}
	}
}

func canonicalPrimary(lock Lock) Key {
	if lock.Primary != "" {
		return lock.Primary
	}
	return lock.Key
}

func cloneBytes(in []byte) []byte {
	if in == nil {
		return nil
	}
	out := make([]byte, len(in))
	copy(out, in)
	return out
}

func cloneWrite(in WriteRecord) WriteRecord {
	in.Value = cloneBytes(in.Value)
	return in
}

func cloneLock(in Lock) Lock {
	in.Value = cloneBytes(in.Value)
	in.Secondaries = append([]Key(nil), in.Secondaries...)
	return in
}

func (sh *Shard) appendWriteLocked(key Key, record WriteRecord) {
	record = cloneWrite(record)
	records := sh.writes[key]
	for i := range records {
		if records[i].Kind == record.Kind &&
			records[i].StartTS == record.StartTS &&
			records[i].CommitTS == record.CommitTS {
			records[i] = record
			sh.writes[key] = records
			return
		}
	}
	records = append(records, record)
	sort.SliceStable(records, func(i, j int) bool {
		if records[i].CommitTS == records[j].CommitTS {
			return records[i].StartTS < records[j].StartTS
		}
		return records[i].CommitTS < records[j].CommitTS
	})
	sh.writes[key] = records
}

func (sh *Shard) hasRollbackLocked(key Key, startTS uint64) bool {
	for _, record := range sh.writes[key] {
		if record.Kind == WriteKindRollback && record.StartTS == startTS {
			return true
		}
	}
	return false
}

func (sh *Shard) committedWriteLocked(key Key, startTS uint64) (WriteRecord, bool) {
	var found WriteRecord
	ok := false
	for _, record := range sh.writes[key] {
		if record.Kind == WriteKindRollback || record.StartTS != startTS {
			continue
		}
		if !ok || record.CommitTS > found.CommitTS {
			found = record
			ok = true
		}
	}
	return found, ok
}
