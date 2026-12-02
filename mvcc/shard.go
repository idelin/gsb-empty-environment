package mvcc

import (
	"fmt"
	"sort"
	"sync"
	"time"

	"prescreen.local/ps-76a561d8b7/hlc"
)

// version is one committed multi-version entry. Versions on a shard are kept
// sorted by Timestamp in descending order.
type version struct {
	TS     hlc.Timestamp
	Value  []byte
	Origin NodeID
}

// intent is an uncommitted write intent.
type intent struct {
	holder *Txn
	value  []byte
	origin NodeID
}

// tsCacheEntry records the highest timestamp at which a key was read and the
// transaction that performed the read (its own later writes are allowed).
type tsCacheEntry struct {
	ts    hlc.Timestamp
	txnID TxnID
}

// Shard is one multi-version key-value shard hosted on a node.
type Shard struct {
	id        NodeID
	maxOffset int64
	clock     *hlc.Clock
	mu        sync.Mutex
	versions  map[string][]version
	intents   map[string]*intent
	tsCache   map[string]tsCacheEntry
}

// NewShard creates a shard with the given node id, the node's HLC clock and
// the cluster-wide max offset.
func NewShard(id NodeID, clock *hlc.Clock, maxOffset time.Duration) *Shard {
	return &Shard{
		id:        id,
		maxOffset: int64(maxOffset),
		clock:     clock,
		versions:  make(map[string][]version),
		intents:   make(map[string]*intent),
		tsCache:   make(map[string]tsCacheEntry),
	}
}

// ID returns the hosting node's id.
func (s *Shard) ID() NodeID { return s.id }

// hostClock returns the HLC clock of the node hosting this shard.
func (s *Shard) hostClock() *hlc.Clock { return s.clock }

// waitForIntent blocks until the intent on key is resolved or the timeout
// elapses. The caller must hold s.mu, which is released while the caller
// sleeps and re-acquired on every re-check; short sleeps avoid lock-ordering
// hazards between waiters, pushers and committers.
func (s *Shard) waitForIntent(key string) error {
	deadline := time.Now().Add(IntentWaitTimeout)
	for {
		if _, ok := s.intents[key]; !ok {
			return nil
		}
		s.mu.Unlock()
		if time.Now().After(deadline) {
			s.mu.Lock()
			return fmt.Errorf("%w: key %q on node %s", ErrIntentWaitTimeout, key, s.id)
		}
		time.Sleep(time.Millisecond)
		s.mu.Lock()
	}
}

// recordRead updates the timestamp cache entry for key unless a later read was
// already recorded. The caller must hold s.mu.
func (s *Shard) recordRead(txn *Txn, key string, readTS hlc.Timestamp) {
	entry, ok := s.tsCache[key]
	if !ok || readTS.After(entry.ts) {
		s.tsCache[key] = tsCacheEntry{ts: readTS, txnID: txn.id}
	}
}

// checkTimestampCache rejects writes that would commit a version at or below a
// previously observed read timestamp for the same key. Reads performed by the
// writing transaction itself are ignored. The caller must hold s.mu.
func (s *Shard) checkTimestampCache(txn *Txn, key string, commitTS hlc.Timestamp) error {
	entry, ok := s.tsCache[key]
	if !ok || entry.txnID == txn.id {
		return nil
	}
	if commitTS.LessEq(entry.ts) {
		return &WriteTooOldError{Key: key, AttemptTS: commitTS, ExistingTS: entry.ts}
	}
	return nil
}

// pushTxn implements PushTxn semantics for a single intent holder. It must be
// called with the shard lock held; the holder's own lock is nested below it.
// On success the caller re-checks the holder's state under the same lock.
func pushTxn(pusher, holder *Txn, pushTS hlc.Timestamp, abort bool) bool {
	holder.mu.Lock()
	defer holder.mu.Unlock()

	if holder.status != txnPending {
		return true
	}
	if abort {
		if pusher.strongerThan(holder) {
			holder.status = txnAborted
			return true
		}
		return false
	}
	// Timestamp push: every pending transaction can be pushed forward.
	if pushTS.After(holder.readFloor) {
		holder.readFloor = pushTS
	}
	return true
}

// Get serves a read from the shard inside the given transaction.
//
// It captures an observed timestamp on first contact, waits for or pushes any
// foreign write intent, runs the uncertainty scan over committed versions and
// finally returns the visible snapshot value (nil when the key is absent).
func (s *Shard) Get(txn *Txn, key string) ([]byte, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if err := txn.checkAlive(); err != nil {
		return nil, err
	}
	if err := txn.captureObserved(s); err != nil {
		return nil, err
	}

readLoop:
	for {
		if cur, ok := s.intents[key]; ok {
			if cur.holder.id == txn.id {
				return cur.value, nil
			}
			if !pushTxn(txn, cur.holder, txn.ReadTimestamp(), false) {
				return nil, &TransactionConflictError{Key: key, HolderID: cur.holder.id}
			}
			if err := s.waitForIntent(key); err != nil {
				return nil, err
			}
			if err := txn.checkAlive(); err != nil {
				return nil, err
			}
			continue readLoop
		}

		readTS := txn.ReadTimestamp()
		// The uncertainty window covers every HLC timestamp whose physical
		// component is at most readTS.WallTime+maxOffset, regardless of its
		// logical component. MaxInt32 as the logical bound therefore denotes
		// "end of the physical instant", keeping timestamps issued as logical
		// ticks at the boundary wall time inside the half-open interval.
		maxTS := hlc.Timestamp{WallTime: readTS.WallTime + s.maxOffset, Logical: 1<<31 - 1}
		observed, hasObserved := txn.ObservedTimestamp(s.id)

		for _, v := range s.versions[key] {
			if v.TS.LessEq(readTS) {
				break // remaining versions are even older.
			}
			if v.TS.After(maxTS) {
				continue
			}
			// An observed timestamp proves this node had not issued v yet
			// when the transaction first contacted it: that version is not in
			// the transaction's uncertain future and is simply invisible.
			if hasObserved && v.TS.LessEq(observed) {
				continue
			}
			return nil, &ReadWithinUncertaintyIntervalError{
				ReadTS:     readTS,
				MaxTS:      maxTS,
				ConflictTS: v.TS,
				NodeID:     s.id,
				Key:        key,
			}
		}

		s.recordRead(txn, key, readTS)
		txn.recordReadSnapshot(s.id, key, readTS)
		for _, v := range s.versions[key] {
			if v.TS.LessEq(readTS) {
				return v.Value, nil
			}
		}
		return nil, nil
	}
}

// Put stages a write intent on the shard. A foreign intent is pushed (writers
// may request abort when they outrank the holder); same-key re-writes inside
// one transaction replace its own intent.
func (s *Shard) Put(txn *Txn, key string, value []byte) error {
	s.mu.Lock()
	defer s.mu.Unlock()

	if err := txn.checkAlive(); err != nil {
		return err
	}
	if err := txn.captureObserved(s); err != nil {
		return err
	}

writeLoop:
	for {
		if cur, ok := s.intents[key]; ok {
			if cur.holder.id == txn.id {
				cur.value = value
				return nil
			}
			if !pushTxn(txn, cur.holder, txn.ReadTimestamp(), true) {
				return &TransactionConflictError{Key: key, HolderID: cur.holder.id}
			}
			// The holder is now aborted; remove its stale intent locally and
			// let polling waiters re-evaluate on their next lock acquisition.
			delete(s.intents, key)
			continue writeLoop
		}

		s.intents[key] = &intent{holder: txn, value: value, origin: s.id}
		txn.addWriteKey(s, key)
		return nil
	}
}

// commitIntent turns the transaction's intent on key into a committed version
// at commitTS after enforcing the timestamp cache. The caller must hold s.mu.
func (s *Shard) commitIntent(txn *Txn, key string, commitTS hlc.Timestamp) error {
	cur, ok := s.intents[key]
	if !ok || cur.holder.id != txn.id {
		return &TransactionAbortedError{TxnID: txn.id}
	}
	if err := s.checkTimestampCache(txn, key, commitTS); err != nil {
		return err
	}

	versions := s.versions[key]
	idx := sort.Search(len(versions), func(i int) bool {
		return versions[i].TS.Before(commitTS)
	})
	versions = append(versions, version{})
	copy(versions[idx+1:], versions[idx:])
	versions[idx] = version{TS: commitTS, Value: cur.value, Origin: cur.origin}
	s.versions[key] = versions

	delete(s.intents, key)
	return nil
}

// rollbackIntents removes all intents still owned by the transaction on this
// shard. The caller must hold s.mu.
func (s *Shard) rollbackIntents(txn *Txn) {
	for key, cur := range s.intents {
		if cur.holder.id == txn.id {
			delete(s.intents, key)
		}
	}
}

// hasIntent reports whether an intent owned by txn currently exists on key.
func (s *Shard) hasIntent(txn *Txn, key string) bool {
	cur, ok := s.intents[key]
	return ok && cur.holder.id == txn.id
}

// checkWriteConflict detects a committed version of key published strictly
// after this transaction's read snapshot. Together with intent handling this
// prevents lost updates for read-modify-write transactions. The caller must
// hold s.mu.
func (s *Shard) checkWriteConflict(txn *Txn, key string) error {
	snapTS, read := txn.readSnapshotTS(s.id, key)
	if !read {
		return nil
	}
	for _, v := range s.versions[key] {
		if v.TS.After(snapTS) {
			return &WriteConflictError{Key: key, ExistingTS: v.TS}
		}
		break // versions are descending; the first entry is the newest.
	}
	return nil
}
