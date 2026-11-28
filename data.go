package mvcc

import (
	"sort"
	"strings"
)

// Get reads key at the transaction's fixed snapshot. A missing row is reported
// with ErrKeyNotFound. The read acquires a row-level SIREAD lock, even when the
// key does not currently exist.
func (tx *Txn) Get(key string) (any, error) {
	db := tx.db
	db.mu.Lock()
	defer db.mu.Unlock()

	if err := db.checkActiveLocked(tx); err != nil {
		return nil, err
	}
	if err := db.acquireSIREADLocked(tx, SIREADLock{Kind: LockPoint, Key: key}); err != nil {
		return nil, err
	}
	v, ok := db.visibleVersionLocked(tx, key)
	if !ok || v.deleted {
		return nil, ErrKeyNotFound
	}
	return cloneValue(v.value), nil
}

// Read is an alias for Get.
func (tx *Txn) Read(key string) (any, error) { return tx.Get(key) }

// GetString reads a row and requires its value to be a string.
func (tx *Txn) GetString(key string) (string, error) {
	value, err := tx.Get(key)
	if err != nil {
		return "", err
	}
	s, ok := value.(string)
	if !ok {
		return "", ErrTypeMismatch
	}
	return s, nil
}

// Put inserts or replaces key.
func (tx *Txn) Put(key string, value any) error {
	return tx.write(key, value, writeUpsert)
}

// Set is an alias for Put.
func (tx *Txn) Set(key string, value any) error { return tx.Put(key, value) }

// Insert adds a new key and fails with ErrKeyExists if the row is visible.
func (tx *Txn) Insert(key string, value any) error {
	return tx.write(key, value, writeInsert)
}

// Update replaces an existing row. Updating a missing or deleted row returns
// ErrKeyNotFound.
func (tx *Txn) Update(key string, value any) error {
	return tx.write(key, value, writeUpdate)
}

// Delete appends a tombstone for an existing row.
func (tx *Txn) Delete(key string) error {
	db := tx.db
	db.mu.Lock()
	defer db.mu.Unlock()

	if err := db.checkWritableLocked(tx); err != nil {
		return err
	}
	if err := db.prepareWriteLocked(tx, key, writeDelete); err != nil {
		return err
	}
	db.appendVersionLocked(tx, key, nil, true)
	return db.addReaderConflictsLocked(tx, key)
}

// Remove is an alias for Delete.
func (tx *Txn) Remove(key string) error { return tx.Delete(key) }

// Scan reads all rows with key in the half-open interval [start, end), sorted by
// key. It acquires one range SIREAD predicate lock, including when no row
// matches, so a concurrent insert into the gap is still a phantom conflict.
func (tx *Txn) Scan(start, end string) ([]KV, error) {
	db := tx.db
	db.mu.Lock()
	defer db.mu.Unlock()

	if err := db.checkActiveLocked(tx); err != nil {
		return nil, err
	}
	if err := db.acquireSIREADLocked(tx, SIREADLock{Kind: LockRange, Start: start, End: end}); err != nil {
		return nil, err
	}
	if start >= end {
		return []KV{}, nil
	}
	return db.scanRowsLocked(tx, func(key string) bool {
		return key >= start && key < end
	}), nil
}

// Range is an alias for Scan.
func (tx *Txn) Range(start, end string) ([]KV, error) { return tx.Scan(start, end) }

// ScanAll reads every visible row.
func (tx *Txn) ScanAll() ([]KV, error) {
	db := tx.db
	db.mu.Lock()
	defer db.mu.Unlock()
	if err := db.checkActiveLocked(tx); err != nil {
		return nil, err
	}
	if err := db.acquireSIREADLocked(tx, SIREADLock{Kind: LockAll}); err != nil {
		return nil, err
	}
	return db.scanRowsLocked(tx, func(string) bool { return true }), nil
}

// ScanPrefix reads rows whose keys start with prefix.
func (tx *Txn) ScanPrefix(prefix string) ([]KV, error) {
	db := tx.db
	db.mu.Lock()
	defer db.mu.Unlock()
	if err := db.checkActiveLocked(tx); err != nil {
		return nil, err
	}
	lock := SIREADLock{Kind: LockAll}
	if end, ok := prefixEnd(prefix); ok {
		lock = SIREADLock{Kind: LockRange, Start: prefix, End: end}
	}
	if err := db.acquireSIREADLocked(tx, lock); err != nil {
		return nil, err
	}
	return db.scanRowsLocked(tx, func(key string) bool {
		return strings.HasPrefix(key, prefix)
	}), nil
}

func prefixEnd(prefix string) (string, bool) {
	b := []byte(prefix)
	for i := len(b) - 1; i >= 0; i-- {
		if b[i] != 0xff {
			b[i]++
			return string(b[:i+1]), true
		}
	}
	return "", false
}

// Keys returns the visible keys in [start, end), sorted. It acquires the same
// range SIREAD lock as Scan.
func (tx *Txn) Keys(start, end string) ([]string, error) {
	rows, err := tx.Scan(start, end)
	if err != nil {
		return nil, err
	}
	keys := make([]string, len(rows))
	for i := range rows {
		keys[i] = rows[i].Key
	}
	return keys, nil
}

type writeMode uint8

const (
	writeUpsert writeMode = iota + 1
	writeInsert
	writeUpdate
	writeDelete
)

func (tx *Txn) write(key string, value any, mode writeMode) error {
	if value == nil && mode != writeDelete {
		return ErrNilValue
	}
	db := tx.db
	db.mu.Lock()
	defer db.mu.Unlock()

	if err := db.checkWritableLocked(tx); err != nil {
		return err
	}
	if err := db.prepareWriteLocked(tx, key, mode); err != nil {
		return err
	}
	db.appendVersionLocked(tx, key, value, false)
	return db.addReaderConflictsLocked(tx, key)
}

func (db *DB) checkActiveLocked(tx *Txn) error {
	if err := db.ensureOpenLocked(); err != nil {
		return err
	}
	if tx.state != StatusActive {
		return tx.terminalErrorOrStateLocked()
	}
	return nil
}

func (db *DB) checkWritableLocked(tx *Txn) error {
	if err := db.checkActiveLocked(tx); err != nil {
		return err
	}
	if tx.declaredRO {
		return ErrReadOnly
	}
	return nil
}

func (db *DB) prepareWriteLocked(tx *Txn, key string, mode writeMode) error {
	if owner := db.writeLocks[key]; owner != 0 && owner != tx.ID {
		db.abortLocked(tx, ErrWriteConflict)
		return ErrWriteConflict
	}

	if r := db.data[key]; r != nil {
		for _, v := range r.versions {
			creator := db.txns[v.creator]
			if creator != nil && creator.state == StatusCommitted && v.commitSeq > tx.Snapshot.MaxCommitSeq {
				db.abortLocked(tx, ErrWriteConflict)
				return ErrWriteConflict
			}
		}
	}

	switch mode {
	case writeInsert:
		if v, ok := db.visibleVersionLocked(tx, key); ok && !v.deleted {
			return ErrKeyExists
		}
	case writeUpdate, writeDelete:
		v, ok := db.visibleVersionLocked(tx, key)
		if !ok || v.deleted {
			return ErrKeyNotFound
		}
	}

	db.writeLocks[key] = tx.ID
	return nil
}

func (db *DB) appendVersionLocked(tx *Txn, key string, value any, deleted bool) {
	v := &version{
		value:   cloneValue(value),
		deleted: deleted,
		creator: tx.ID,
	}
	r := db.data[key]
	if r == nil {
		r = &row{}
		db.data[key] = r
	}
	r.versions = append(r.versions, v)
	tx.versions = append(tx.versions, v)
	tx.writes[key] = struct{}{}
	db.recordWriterLocked(key, tx.ID)
}

func (db *DB) visibleVersionLocked(tx *Txn, key string) (*version, bool) {
	r := db.data[key]
	if r == nil {
		return nil, false
	}
	for i := len(r.versions) - 1; i >= 0; i-- {
		v := r.versions[i]
		if v.creator == tx.ID {
			return v, true
		}
		creator := db.txns[v.creator]
		if creator == nil || creator.state != StatusCommitted {
			continue
		}
		if v.commitSeq <= tx.Snapshot.MaxCommitSeq {
			return v, true
		}
	}
	return nil, false
}

func (db *DB) scanRowsLocked(tx *Txn, match func(string) bool) []KV {
	keys := make([]string, 0, len(db.data))
	for key := range db.data {
		if match(key) {
			keys = append(keys, key)
		}
	}
	sort.Strings(keys)

	out := make([]KV, 0, len(keys))
	for _, key := range keys {
		v, ok := db.visibleVersionLocked(tx, key)
		if !ok || v.deleted {
			continue
		}
		out = append(out, KV{Key: key, Value: cloneValue(v.value)})
	}
	return out
}

// VisibleAt returns whether a key is present in the transaction snapshot,
// without acquiring a new SIREAD lock.
func (tx *Txn) VisibleAt(key string) (any, bool) {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	if tx.state != StatusActive {
		return nil, false
	}
	v, ok := tx.db.visibleVersionLocked(tx, key)
	if !ok || v.deleted {
		return nil, false
	}
	return cloneValue(v.value), true
}

// KeyInRange is a small convenience for callers that want to use the same
// half-open range semantics as Scan.
func KeyInRange(key, start, end string) bool {
	return key >= start && key < end
}

// HasPrefix is a convenience used by ScanPrefix.
func HasPrefix(key, prefix string) bool { return strings.HasPrefix(key, prefix) }
