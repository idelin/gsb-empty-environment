package mvcc

import (
	"bytes"
	"sort"
	"time"
)

// LeaseID identifies a lease. Lease 0 means "no lease".
type LeaseID int64

// NoLease is the zero lease: keys are never auto-deleted.
const NoLease LeaseID = 0

type leaseItem struct {
	id     LeaseID
	ttl    time.Duration
	expiry time.Time
	keys   map[string]struct{}
}

// GrantLease creates a lease with the given TTL and returns its ID. When
// the lease expires or is revoked, every attached key is deleted in one
// atomic batch.
func (s *Store) GrantLease(ttl time.Duration) LeaseID {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.nextLease++
	id := s.nextLease
	s.leases[id] = &leaseItem{
		id:     id,
		ttl:    ttl,
		expiry: time.Now().Add(ttl),
		keys:   make(map[string]struct{}),
	}
	return id
}

// KeepAliveLease refreshes the lease's expiry to now+TTL.
func (s *Store) KeepAliveLease(id LeaseID) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	l := s.leases[id]
	if l == nil {
		return ErrLeaseNotFound
	}
	l.expiry = time.Now().Add(l.ttl)
	return nil
}

// LeaseKeys returns the sorted keys currently attached to the lease.
func (s *Store) LeaseKeys(id LeaseID) [][]byte {
	s.mu.RLock()
	defer s.mu.RUnlock()
	l := s.leases[id]
	if l == nil {
		return nil
	}
	keys := make([][]byte, 0, len(l.keys))
	for k := range l.keys {
		keys = append(keys, []byte(k))
	}
	sort.Slice(keys, func(i, j int) bool { return bytes.Compare(keys[i], keys[j]) < 0 })
	return keys
}

// RevokeLease deletes every key attached to the lease in a single write
// batch: all deletes share one main revision with increasing sub
// revisions. It returns the main revision of the cascade.
func (s *Store) RevokeLease(id LeaseID) (int64, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	l := s.leases[id]
	if l == nil {
		return 0, ErrLeaseNotFound
	}
	keys := make([][]byte, 0, len(l.keys))
	for k := range l.keys {
		keys = append(keys, []byte(k))
	}
	sort.Slice(keys, func(i, j int) bool { return bytes.Compare(keys[i], keys[j]) < 0 })
	s.batch = s.batch[:0]
	for _, k := range keys {
		s.deleteRangeLocked(k, nil, s.currentRev.Main)
	}
	delete(s.leases, id)
	s.endBatch()
	return s.currentRev.Main, nil
}

// ExpiredLeases returns the IDs of leases whose expiry is before now.
func (s *Store) ExpiredLeases(now time.Time) []LeaseID {
	s.mu.RLock()
	defer s.mu.RUnlock()
	var ids []LeaseID
	for id, l := range s.leases {
		if now.After(l.expiry) {
			ids = append(ids, id)
		}
	}
	return ids
}

func (s *Store) checkLeaseLocked(id LeaseID) error {
	if id == NoLease {
		return nil
	}
	if s.leases[id] == nil {
		return ErrLeaseNotFound
	}
	return nil
}

func (s *Store) attachLeaseLocked(key []byte, id LeaseID) {
	l := s.leases[id]
	if l == nil {
		return
	}
	s.keyLease[string(key)] = id
	l.keys[string(key)] = struct{}{}
}

func (s *Store) detachLeaseLocked(key []byte) {
	id, ok := s.keyLease[string(key)]
	if !ok {
		return
	}
	if l := s.leases[id]; l != nil {
		delete(l.keys, string(key))
	}
	delete(s.keyLease, string(key))
}
