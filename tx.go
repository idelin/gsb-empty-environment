package ssi

import (
	"sort"
)

// Get reads the value visible to this transaction's snapshot. A point
// SIREAD predicate is acquired for key, so a concurrent insert/delete or
// update of the same key creates an rw-antidependency.
func (t *Tx) Get(key []byte) ([]byte, error) {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()

	if err := t.checkActiveLocked(); err != nil {
		return nil, err
	}

	lock := t.engine.addPointPredicateLocked(t, key)
	t.engine.detectReadConflictsLocked(t, lock)

	value, deleted, found := t.engine.readVersionLocked(t, string(key))
	if !found || deleted {
		return nil, ErrNotFound
	}
	return value, nil
}

// Scan returns all live records with keys in the half-open range [low, high).
// A nil low means the minimum key; a nil high means the maximum key.
//
// The range predicate is a SIREAD lock. It matches keys that do not exist yet
// as well as existing keys, which lets a later concurrent insert into the
// interval be recorded as a phantom rw-antidependency.
func (t *Tx) Scan(low, high []byte) ([]KeyValue, error) {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()

	if err := t.checkActiveLocked(); err != nil {
		return nil, err
	}

	lock := t.engine.addRangePredicateLocked(t, low, high)
	t.engine.detectReadConflictsLocked(t, lock)

	start := 0
	if low != nil {
		start = sort.SearchStrings(t.engine.keyOrder, string(low))
	}
	end := len(t.engine.keyOrder)
	if high != nil {
		end = sort.SearchStrings(t.engine.keyOrder, string(high))
	}

	results := make([]KeyValue, 0)
	for index := start; index < end; index++ {
		key := t.engine.keyOrder[index]
		value, deleted, found := t.engine.readVersionLocked(t, key)
		if !found || deleted {
			continue
		}
		results = append(results, KeyValue{Key: cloneBytes([]byte(key)), Value: value})
	}
	return results, nil
}

// Put writes a key in this transaction's private write set. The write becomes
// visible atomically at Commit.
func (t *Tx) Put(key, value []byte) error {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()

	if err := t.checkActiveLocked(); err != nil {
		return err
	}

	keyText := string(key)
	t.changes[keyText] = &change{
		key:   cloneBytes(key),
		value: cloneBytes(value),
	}
	if t.engine.pendingWrites[keyText] == nil {
		t.engine.pendingWrites[keyText] = make(map[uint64]*change)
	}
	t.engine.pendingWrites[keyText][t.id] = t.changes[keyText]
	t.engine.insertKeyOrderLocked(keyText)
	t.engine.detectWriteConflictsLocked(t, key)
	return nil
}

// Delete records a tombstone in this transaction's private write set.
func (t *Tx) Delete(key []byte) error {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()

	if err := t.checkActiveLocked(); err != nil {
		return err
	}

	keyText := string(key)
	t.changes[keyText] = &change{
		key:     cloneBytes(key),
		deleted: true,
	}
	if t.engine.pendingWrites[keyText] == nil {
		t.engine.pendingWrites[keyText] = make(map[uint64]*change)
	}
	t.engine.pendingWrites[keyText][t.id] = t.changes[keyText]
	t.engine.insertKeyOrderLocked(keyText)
	t.engine.detectWriteConflictsLocked(t, key)
	return nil
}
