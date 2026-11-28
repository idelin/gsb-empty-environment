package spanner

import "sync"

type lockMode int

const (
	modeRead lockMode = iota
	modeWrite
)

type lockGrant struct {
	txn  *shardTxn
	mode lockMode
}

// lockTable implements per-key read/write locks with the Wound-Wait
// deadlock-prevention protocol: an older transaction (smaller transaction ID)
// wounds (aborts) younger conflicting lock holders, while a younger
// transaction waits for older holders. Transactions that have already
// prepared can never be wounded, because their locks must survive until the
// 2PC outcome is known.
type lockTable struct {
	mu      sync.Mutex
	holders map[string]map[uint64]lockGrant
	// notify is closed and replaced on every lock-table state change, so
	// waiters can select on it together with their transaction's abort
	// channel (a wound must wake victims waiting on OTHER shards' tables).
	notify chan struct{}
}

func newLockTable() *lockTable {
	lt := &lockTable{
		holders: make(map[string]map[uint64]lockGrant),
		notify:  make(chan struct{}),
	}
	return lt
}

// acquire blocks until st holds the requested lock on key, wounds younger
// conflicting holders, or returns ErrTxnAborted if st was wounded or aborted
// while waiting.
func (lt *lockTable) acquire(st *shardTxn, key string, mode lockMode) error {
	for {
		lt.mu.Lock()
		if st.isAborted() {
			lt.mu.Unlock()
			return ErrTxnAborted
		}
		holders := lt.holders[key]
		if g, ok := holders[st.id]; ok && (g.mode == modeWrite || mode == modeRead) {
			// Already held at a sufficient mode (also covers re-entrant
			// requests and read->read).
			lt.mu.Unlock()
			return nil
		}
		var conflicts []*shardTxn
		for id, g := range holders {
			if id == st.id {
				continue
			}
			if mode == modeWrite || g.mode == modeWrite {
				conflicts = append(conflicts, g.txn)
			}
		}
		if len(conflicts) == 0 {
			if holders == nil {
				holders = make(map[uint64]lockGrant)
				lt.holders[key] = holders
			}
			holders[st.id] = lockGrant{txn: st, mode: mode}
			lt.mu.Unlock()
			return nil
		}
		// Wound-Wait: only an older transaction may wound, and only
		// younger, still-active victims are woundable.
		canWound := true
		for _, c := range conflicts {
			if c.fate.aborted.Load() {
				continue // already killed on another shard; clean up below
			}
			if c.id < st.id || c.state.Load() != stateActive {
				canWound = false
				break
			}
		}
		if canWound {
			for _, c := range conflicts {
				if c.wound() {
					lt.releaseLocked(c.id)
				}
			}
			lt.broadcastLocked()
			lt.mu.Unlock()
			continue
		}
		ch := lt.notify
		lt.mu.Unlock()
		select {
		case <-ch:
		case <-st.fate.ch:
		}
	}
}

// grant installs a lock without conflict checks. It is used to rebuild the
// lock table when a participant restarts and recovers prepared transactions.
func (lt *lockTable) grant(st *shardTxn, key string, mode lockMode) {
	lt.mu.Lock()
	defer lt.mu.Unlock()
	if lt.holders[key] == nil {
		lt.holders[key] = make(map[uint64]lockGrant)
	}
	lt.holders[key][st.id] = lockGrant{txn: st, mode: mode}
}

// release drops every lock held by txnID and wakes waiters.
func (lt *lockTable) release(txnID uint64) {
	lt.mu.Lock()
	defer lt.mu.Unlock()
	lt.releaseLocked(txnID)
	lt.broadcastLocked()
}

func (lt *lockTable) broadcastLocked() {
	close(lt.notify)
	lt.notify = make(chan struct{})
}

func (lt *lockTable) releaseLocked(txnID uint64) {
	for key, holders := range lt.holders {
		if _, ok := holders[txnID]; ok {
			delete(holders, txnID)
			if len(holders) == 0 {
				delete(lt.holders, key)
			}
		}
	}
}
