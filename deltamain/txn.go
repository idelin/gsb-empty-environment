package deltamain

// mutationKind distinguishes buffered transaction operations.
type mutationKind int

const (
	mutPut mutationKind = iota
	mutDelete
)

// txnMutation is one buffered key change inside an open transaction.
type txnMutation struct {
	kind  mutationKind
	value []byte
}

// Txn is a snapshot-isolated read-write transaction.
//
// Reads overlay the pinned snapshot with the transaction's own buffered
// mutations, so a same-transaction delete-then-insert (or
// insert-then-delete) is observed correctly by the transaction itself
// while staying invisible to every other transaction until commit.
type Txn struct {
	db      *DB
	view    *View
	readTS  int64
	pending map[string]txnMutation
	done    bool
}

// ReadTS returns the transaction's read watermark.
func (t *Txn) ReadTS() int64 { return t.readTS }

// ViewID returns the pinned topology generation.
func (t *Txn) ViewID() int64 { return t.view.id }

// Put buffers an insert or update of key.
func (t *Txn) Put(key string, value []byte) {
	t.pending[key] = txnMutation{kind: mutPut, value: cloneBytes(value)}
}

// Delete buffers a tombstone for key. Deleting a key that the
// transaction itself inserted simply cancels that insert.
func (t *Txn) Delete(key string) {
	t.pending[key] = txnMutation{kind: mutDelete}
}

// Get reads key through the transaction's private snapshot.
func (t *Txn) Get(key string) ([]byte, bool) {
	if m, ok := t.pending[key]; ok {
		if m.kind == mutDelete {
			return nil, false
		}
		return cloneBytes(m.value), true
	}
	return t.view.get(key, t.readTS)
}

// Has reports whether key is visible inside the transaction.
func (t *Txn) Has(key string) bool {
	_, ok := t.Get(key)
	return ok
}

// Scan returns the snapshot rows overlaid with buffered mutations.
func (t *Txn) Scan() map[string][]byte {
	result := t.view.scan(t.readTS)
	for key, m := range t.pending {
		if m.kind == mutDelete {
			delete(result, key)
		} else {
			result[key] = cloneBytes(m.value)
		}
	}
	return result
}

// Changes returns the buffered writes, intended for tests and auditing.
func (t *Txn) Changes() map[string][]byte {
	out := make(map[string][]byte, len(t.pending))
	for key, m := range t.pending {
		if m.kind == mutPut {
			out[key] = cloneBytes(m.value)
		}
	}
	return out
}

// Rollback discards all buffered mutations and releases the view pin.
func (t *Txn) Rollback() {
	if t.done {
		return
	}
	t.done = true
	t.pending = nil
	t.db.releaseView(t.view)
}

// Commit applies the buffered mutations atomically with respect to other
// transactions and returns the allocated commit timestamp.
//
// Commit is serialized by commitMu. Under that lock it:
//  1. re-reads the latest touch timestamp of every written key and
//     rejects the transaction if a concurrent committer moved it past
//     the read watermark (snapshot-isolation first-committer-wins);
//  2. allocates one commit timestamp as the write watermark;
//  3. tombstones the newest alive version of each deleted key on the
//     layer that owns it, using that layer's independent delete bitmap;
//  4. appends each new version to the active Delta2.
//
// The same commitMu is held by merge freeze and cutover, guaranteeing a
// commit can never be half applied across a topology switch.
func (t *Txn) Commit() (int64, error) {
	if t.done {
		return 0, ErrClosed
	}
	t.done = true
	defer t.db.releaseView(t.view)

	t.db.commitMu.Lock()
	defer t.db.commitMu.Unlock()

	t.db.mu.Lock()
	if t.db.closed {
		t.db.mu.Unlock()
		return 0, ErrClosed
	}
	current := t.db.view
	t.db.mu.Unlock()

	for key := range t.pending {
		if current.latestTouchTS(key) > t.readTS {
			return 0, ErrConflict
		}
	}

	commitTS := t.db.tickLocked()
	delta2 := current.delta2

	for key, m := range t.pending {
		switch m.kind {
		case mutDelete:
			// Route through the current topology: its layers are the
			// same shared objects the transaction read, possibly
			// reorganized by a merge that raced with this transaction.
			current.deleteKey(key, commitTS)
		case mutPut:
			// New versions always land in the currently active Delta2,
			// never in the delta the transaction happened to pin, which
			// may have been frozen by a merge meanwhile.
			delta2.Append(Entry{Key: key, Value: m.value, InsertTS: commitTS})
		}
	}
	return commitTS, nil
}
