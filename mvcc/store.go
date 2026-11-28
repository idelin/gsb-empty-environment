// Package mvcc is a zero-dependency, etcd-style MVCC key-value engine with
// multi-generation key indexes, atomic transactions, watch streams with
// historical catch-up, safe compaction and lease-based cascading deletes.
package mvcc

import (
	"sort"
	"sync"
)

// kvEntry is the value stored for one revision of a key.
type kvEntry struct {
	kv        KeyValue
	tombstone bool
}

// RangeResponse is the result of a Range query.
type RangeResponse struct {
	Kvs   []KeyValue
	Count int64
	Rev   int64
}

// Store is a multi-version, revisioned key-value store. All methods are
// safe for concurrent use.
type Store struct {
	mu             sync.RWMutex
	currentRev     Revision
	compactMainRev int64
	idx            *treeIndex
	data           map[Revision]kvEntry
	// eventLog holds every event since the last compaction, ordered by
	// (Main, Sub). It backs historical catch-up of unsynced watchers.
	eventLog []Event
	// batch accumulates the events of the in-flight write batch.
	batch       []Event
	batchRev    Revision
	batchActive bool

	leases    map[LeaseID]*leaseItem
	keyLease  map[string]LeaseID
	nextLease LeaseID
}

// NewStore creates an empty Store.
func NewStore() *Store {
	return &Store{
		idx:      newTreeIndex(),
		data:     make(map[Revision]kvEntry),
		leases:   make(map[LeaseID]*leaseItem),
		keyLease: make(map[string]LeaseID),
	}
}

// Rev returns the current main revision.
func (s *Store) Rev() int64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.currentRev.Main
}

// CompactRev returns the current compacted main revision.
func (s *Store) CompactRev() int64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.compactMainRev
}

// Changes returns the events of the most recently committed write batch.
// It is only meaningful to the WatchableStore wrapper that serializes
// writes.
func (s *Store) Changes() []Event { return s.batch }

// allocRev hands out the next (Main, Sub) revision of the current batch,
// lazily bumping Main on the first write of the batch.
func (s *Store) allocRev() Revision {
	if !s.batchActive {
		s.batchActive = true
		s.batchRev = Revision{Main: s.currentRev.Main + 1, Sub: 0}
	}
	r := s.batchRev
	s.batchRev.Sub++
	return r
}

// endBatch commits the batch revision and appends batched events to the
// event log. A batch without writes leaves the revision untouched.
func (s *Store) endBatch() {
	if !s.batchActive {
		return
	}
	s.batchActive = false
	s.currentRev = s.batchRev
	s.eventLog = append(s.eventLog, s.batch...)
}

// getLocked returns the key's value as of atRev. The caller must hold s.mu.
func (s *Store) getLocked(key []byte, atRev int64) (KeyValue, bool) {
	ki := s.idx.KeyIndex(key)
	if ki == nil {
		return KeyValue{}, false
	}
	mod, _, _, err := ki.get(atRev)
	if err != nil {
		return KeyValue{}, false
	}
	e, ok := s.data[mod]
	if !ok || e.tombstone {
		return KeyValue{}, false
	}
	return e.kv, true
}

// putLocked writes key=value in the current batch. rrev is the read
// revision used to compute the overwritten value. The caller must hold
// s.mu and must have validated the lease.
func (s *Store) putLocked(key, value []byte, lease LeaseID, rrev int64) {
	prev, hasPrev := s.getLocked(key, rrev)
	rev := s.allocRev()
	created, ver := s.idx.Put(key, rev)
	kv := KeyValue{
		Key:            append([]byte(nil), key...),
		Value:          append([]byte(nil), value...),
		CreateRevision: created.Main,
		ModRevision:    rev.Main,
		Version:        ver,
		Lease:          int64(lease),
	}
	s.data[rev] = kvEntry{kv: kv}
	evKv := kv
	ev := Event{Type: PUT, Kv: &evKv}
	if hasPrev {
		p := prev
		ev.PrevKv = &p
	}
	s.batch = append(s.batch, ev)
	if hasPrev {
		s.detachLeaseLocked(key)
	}
	if lease != NoLease {
		s.attachLeaseLocked(key, lease)
	}
}

// deleteRangeLocked deletes every live key in [key, end) in the current
// batch. rrev is the read revision used to find targets and compute
// previous values. The caller must hold s.mu.
func (s *Store) deleteRangeLocked(key, end []byte, rrev int64) (int64, []KeyValue) {
	var keys [][]byte
	s.idx.visit(key, end, func(ki *keyIndex) {
		mod, _, _, err := ki.get(rrev)
		if err != nil {
			return
		}
		if e, ok := s.data[mod]; ok && !e.tombstone {
			keys = append(keys, ki.key)
		}
	})
	var prevs []KeyValue
	for _, k := range keys {
		ki := s.idx.KeyIndex(k)
		if ki == nil {
			continue
		}
		if g := ki.generations[len(ki.generations)-1]; g.tomb {
			// already deleted earlier in this batch
			continue
		}
		prev, _ := s.getLocked(k, rrev)
		rev := s.allocRev()
		if err := s.idx.Tombstone(k, rev); err != nil {
			continue
		}
		s.data[rev] = kvEntry{
			tombstone: true,
			kv:        KeyValue{Key: append([]byte(nil), k...), ModRevision: rev.Main},
		}
		evKv := KeyValue{Key: append([]byte(nil), k...), ModRevision: rev.Main}
		p := prev
		s.batch = append(s.batch, Event{Type: DELETE, Kv: &evKv, PrevKv: &p})
		prevs = append(prevs, prev)
		s.detachLeaseLocked(k)
	}
	return int64(len(prevs)), prevs
}

// Put creates or updates key and returns the new main revision.
func (s *Store) Put(key, value []byte, lease LeaseID) (int64, error) {
	if len(key) == 0 {
		return 0, ErrEmptyKey
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.checkLeaseLocked(lease); err != nil {
		return 0, err
	}
	s.batch = s.batch[:0]
	s.putLocked(key, value, lease, s.currentRev.Main)
	s.endBatch()
	return s.currentRev.Main, nil
}

// DeleteRange deletes every key in [key, end) and returns the number of
// deleted keys and the main revision of the delete batch.
func (s *Store) DeleteRange(key, end []byte) (int64, int64, error) {
	if len(key) == 0 {
		return 0, 0, ErrEmptyKey
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.batch = s.batch[:0]
	n, _ := s.deleteRangeLocked(key, end, s.currentRev.Main)
	s.endBatch()
	return n, s.currentRev.Main, nil
}

// Range returns the keys in [key, end) as of atRev (atRev == 0 means the
// current revision), in ascending key order. A positive limit caps the
// number of returned pairs while Count still reports the total.
func (s *Store) Range(key, end []byte, limit, atRev int64) (*RangeResponse, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.rangeLocked(key, end, limit, atRev)
}

// rangeLocked validates atRev against the compacted and current revisions.
func (s *Store) rangeLocked(key, end []byte, limit, atRev int64) (*RangeResponse, error) {
	if len(key) == 0 {
		return nil, ErrEmptyKey
	}
	if atRev > 0 {
		if atRev < s.compactMainRev {
			return nil, ErrCompacted
		}
		if atRev > s.currentRev.Main {
			return nil, ErrFutureRev
		}
	} else {
		atRev = s.currentRev.Main
	}
	return s.rangeKeysLocked(key, end, limit, atRev), nil
}

// rangeKeysLocked performs the scan without revision validation; it is
// used for in-transaction reads at the transaction's write revision.
func (s *Store) rangeKeysLocked(key, end []byte, limit, atRev int64) *RangeResponse {
	var kvs []KeyValue
	var count int64
	s.idx.visit(key, end, func(ki *keyIndex) {
		mod, _, _, err := ki.get(atRev)
		if err != nil {
			return
		}
		if e, ok := s.data[mod]; ok && !e.tombstone {
			count++
			if limit <= 0 || int64(len(kvs)) < limit {
				kvs = append(kvs, e.kv)
			}
		}
	})
	return &RangeResponse{Kvs: kvs, Count: count, Rev: s.currentRev.Main}
}

// Compact removes all revisions shadowed at rev while keeping the version
// of every key that is alive at rev. It returns ErrCompacted if rev is not
// newer than the current compacted revision and ErrFutureRev if rev is
// ahead of the store.
func (s *Store) Compact(rev int64) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if rev <= s.compactMainRev {
		return ErrCompacted
	}
	if rev > s.currentRev.Main {
		return ErrFutureRev
	}
	available := make(map[Revision]struct{})
	s.idx.Compact(rev, available)
	for r := range available {
		delete(s.data, r)
	}
	// events at or below rev can never be needed again: watchers starting
	// at or below rev are canceled instead of replayed.
	i := sort.Search(len(s.eventLog), func(i int) bool {
		return s.eventLog[i].Kv.ModRevision > rev
	})
	s.eventLog = append([]Event(nil), s.eventLog[i:]...)
	s.compactMainRev = rev
	return nil
}

// eventsSince returns every logged event with ModRevision >= rev.
func (s *Store) eventsSince(rev int64) []Event {
	s.mu.RLock()
	defer s.mu.RUnlock()
	i := sort.Search(len(s.eventLog), func(i int) bool {
		return s.eventLog[i].Kv.ModRevision >= rev
	})
	return s.eventLog[i:]
}
