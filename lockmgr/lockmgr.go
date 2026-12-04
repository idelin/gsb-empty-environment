package lockmgr

import (
	"errors"
	"fmt"
	"sort"
	"sync"
)

// Policy selects the deadlock-prevention protocol used by a Manager.
type Policy int

const (
	// WaitDie implements the non-preemptive Wait-Die protocol. Older
	// requesters wait for younger holders; younger requesters against older
	// holders die (abort) and retry with their original timestamp.
	WaitDie Policy = iota

	// WoundWait implements the preemptive Wound-Wait protocol. Older
	// requesters wound (abort) younger conflicting holders; younger
	// requesters wait for older holders.
	WoundWait
)

// String returns the canonical protocol name.
func (p Policy) String() string {
	switch p {
	case WaitDie:
		return "Wait-Die"
	case WoundWait:
		return "Wound-Wait"
	default:
		return fmt.Sprintf("Policy(%d)", int(p))
	}
}

// Valid reports whether p is a supported protocol.
func (p Policy) Valid() bool { return p == WaitDie || p == WoundWait }

// Mode is a lock mode.
type Mode int

const (
	// Shared (S) locks are compatible with other Shared locks.
	Shared Mode = 1 + iota

	// Exclusive (X) locks conflict with every other lock mode.
	Exclusive
)

// Short aliases matching the S/X notation used in the protocol description.
const (
	S = Shared
	X = Exclusive
)

// String returns "S" for Shared and "X" for Exclusive.
func (m Mode) String() string {
	switch m {
	case Shared:
		return "S"
	case Exclusive:
		return "X"
	default:
		return fmt.Sprintf("Mode(%d)", int(m))
	}
}

// Valid reports whether m is a supported lock mode.
func (m Mode) Valid() bool { return m == Shared || m == Exclusive }

// TxnState is the lifecycle state of a transaction handle.
type TxnState int

const (
	// StateActive means the transaction may acquire locks and has not
	// finished.
	StateActive TxnState = iota
	// StateCommitted means Commit succeeded and all locks were released.
	StateCommitted
	// StateAborted means the transaction was aborted by the user or by
	// the deadlock-prevention protocol; all its locks and queue entries
	// were removed.
	StateAborted
)

// String returns the state name.
func (s TxnState) String() string {
	switch s {
	case StateActive:
		return "active"
	case StateCommitted:
		return "committed"
	case StateAborted:
		return "aborted"
	default:
		return fmt.Sprintf("TxnState(%d)", int(s))
	}
}

// AbortReason records why a transaction was aborted.
type AbortReason int

const (
	// AbortNone is used for transactions that are still active.
	AbortNone AbortReason = iota
	// AbortUser is an explicit Txn.Abort.
	AbortUser
	// AbortDie is a Wait-Die self-abort of a young requester facing an
	// older holder.
	AbortDie
	// AbortWound is a Wound-Wait preemption of a young holder by an
	// older requester.
	AbortWound
)

// String returns the reason name.
func (r AbortReason) String() string {
	switch r {
	case AbortNone:
		return "none"
	case AbortUser:
		return "user"
	case AbortDie:
		return "die"
	case AbortWound:
		return "wound"
	default:
		return fmt.Sprintf("AbortReason(%d)", int(r))
	}
}

// Sentinel errors returned by the package.
var (
	// ErrAborted wraps every protocol-induced abort (Wait-Die die and
	// Wound-Wait wound). Use errors.Is to detect a retryable abort.
	ErrAborted = errors.New("lockmgr: transaction aborted by deadlock-prevention protocol")

	// ErrTxnNotActive is returned when an operation is attempted on a
	// transaction that has already finished or been restarted incorrectly.
	ErrTxnNotActive = errors.New("lockmgr: transaction is not active")

	// ErrTxnCommitted is returned by Commit/Abort/Restart on a committed
	// transaction.
	ErrTxnCommitted = errors.New("lockmgr: transaction already committed")

	// ErrInvalidMode is returned for an unknown lock mode.
	ErrInvalidMode = errors.New("lockmgr: invalid lock mode")
)

// AbortError describes a protocol-induced or explicit abort. It wraps
// ErrAborted so callers can use errors.Is(err, lockmgr.ErrAborted).
type AbortError struct {
	// TxnID is the aborted transaction's unique identifier.
	TxnID uint64
	// Timestamp is the transaction's immutable global timestamp
	// (Older < Younger). Retries reuse it.
	Timestamp uint64
	// Reason is AbortDie, AbortWound or AbortUser.
	Reason AbortReason
	// Policy is the policy in effect when the abort happened.
	Policy Policy
	// Key is the key whose conflict triggered the abort, when known.
	Key string
}

// Error implements error.
func (e *AbortError) Error() string {
	return fmt.Sprintf("lockmgr: transaction %d (timestamp=%d) aborted: reason=%s policy=%s key=%q",
		e.TxnID, e.Timestamp, e.Reason, e.Policy, e.Key)
}

// Unwrap exposes ErrAborted for errors.Is.
func (e *AbortError) Unwrap() error { return ErrAborted }

// Stats is a point-in-time snapshot of Manager counters.
type Stats struct {
	// Started counts Begin calls (including logical transactions whose
	// handles later restart; restarts do not increment this).
	Started uint64
	// Committed counts successful Commit calls.
	Committed uint64
	// UserAborts counts explicit Abort calls.
	UserAborts uint64
	// Dies counts Wait-Die self-aborts.
	Dies uint64
	// Wounds counts Wound-Wait preemptive aborts of victim transactions.
	Wounds uint64
	// LockRequests counts Lock calls accepted by the manager.
	LockRequests uint64
	// Waits counts Lock calls that had to block on a queue.
	Waits uint64
	// UpgradesGranted counts successful S -> X upgrades.
	UpgradesGranted uint64
	// MaxQueueDepth is the largest per-key queue length observed.
	MaxQueueDepth int
}

// HolderInfo describes one granted lock in Snapshot output.
type HolderInfo struct {
	TxnID     uint64
	Timestamp uint64
	Mode      Mode
	// Upgraded is true when the grant originated as an S -> X upgrade.
	Upgraded bool
}

// WaiterInfo describes one queued request in Snapshot output, in queue
// order (upgrade requests may sit at the head).
type WaiterInfo struct {
	TxnID     uint64
	Timestamp uint64
	Mode      Mode
	Upgrade   bool
}

// KeySnapshot is the lock/queue state of one key.
type KeySnapshot struct {
	Key     string
	Holders []HolderInfo
	Waiters []WaiterInfo
}

// Manager is a goroutine-safe Strict 2PL lock manager. All state is guarded
// by its internal mutex; blocking waits are performed on per-request channels
// outside the critical section, so no lock is held while waiting.
type Manager struct {
	mu     sync.Mutex
	policy Policy

	nextTS uint64
	txns   map[uint64]*Txn
	keys   map[string]*keyState

	stats Stats
}

// NewManager creates a lock manager using policy. An invalid policy falls
// back to Wait-Die.
func NewManager(policy Policy) *Manager {
	if !policy.Valid() {
		policy = WaitDie
	}
	return &Manager{
		policy: policy,
		txns:   make(map[uint64]*Txn),
		keys:   make(map[string]*keyState),
	}
}

// Policy returns the currently active protocol.
func (m *Manager) Policy() Policy {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.policy
}

// SetPolicy switches the protocol used for subsequent lock decisions. The
// switch is safe at any time; requests already waiting keep their queue
// position and are driven by the same compatibility pump, while new
// conflict decisions use the new policy.
func (m *Manager) SetPolicy(policy Policy) {
	if !policy.Valid() {
		return
	}
	m.mu.Lock()
	m.policy = policy
	m.mu.Unlock()
}

// Stats returns a copy of the manager counters.
func (m *Manager) Stats() Stats {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.stats
}

// Snapshot returns a deterministic (key-sorted) view of every key that still
// has holders or waiters. Keys with no state are removed internally.
func (m *Manager) Snapshot() []KeySnapshot {
	m.mu.Lock()
	defer m.mu.Unlock()

	keys := make([]string, 0, len(m.keys))
	for key := range m.keys {
		keys = append(keys, key)
	}
	sort.Strings(keys)

	snapshots := make([]KeySnapshot, 0, len(keys))
	for _, key := range keys {
		ks := m.keys[key]
		snap := KeySnapshot{Key: key}
		for _, grant := range ks.granted {
			snap.Holders = append(snap.Holders, HolderInfo{
				TxnID:     grant.txn.id,
				Timestamp: grant.txn.ts,
				Mode:      grant.mode,
				Upgraded:  grant.upgraded,
			})
		}
		for _, req := range ks.queue {
			snap.Waiters = append(snap.Waiters, WaiterInfo{
				TxnID:     req.txn.id,
				Timestamp: req.txn.ts,
				Mode:      req.mode,
				Upgrade:   req.upgrade,
			})
		}
		snapshots = append(snapshots, snap)
	}
	return snapshots
}

// DebugCheck validates the internal consistency invariants of the lock
// table:
//
//   - each key has either any number of compatible S holders or exactly one
//     X holder;
//   - every granted request is back-referenced by its transaction's held
//     map and belongs to an active transaction;
//   - every queued request is the transaction's outstanding pending request
//     and upgrade bases exist in the granted set;
//   - transaction held maps point at live granted entries.
//
// It is intended for tests and diagnostics and returns the first violation
// found.
func (m *Manager) DebugCheck() error {
	m.mu.Lock()
	defer m.mu.Unlock()

	for key, ks := range m.keys {
		if ks.key != key {
			return fmt.Errorf("lockmgr: keyState key %q stored under %q", ks.key, key)
		}

		holderModes := make(map[uint64]Mode)
		xHolders := 0
		for _, grant := range ks.granted {
			if grant.txn == nil {
				return fmt.Errorf("lockmgr: nil transaction in granted list for %q", key)
			}
			if grant.key != key {
				return fmt.Errorf("lockmgr: granted request key %q belongs to key %q", grant.key, key)
			}
			if !grant.granted {
				return fmt.Errorf("lockmgr: unmarked granted request on %q", key)
			}
			if prev, ok := holderModes[grant.txn.id]; ok {
				return fmt.Errorf("lockmgr: transaction %d holds two grants on %q (modes %s and %s)",
					grant.txn.id, key, prev, grant.mode)
			}
			holderModes[grant.txn.id] = grant.mode
			if grant.mode == Exclusive {
				xHolders++
			}
			if grant.txn.state != StateActive {
				return fmt.Errorf("lockmgr: granted lock on %q held by non-active transaction %d (%s)",
					key, grant.txn.id, grant.txn.state)
			}
			owned, ok := grant.txn.held[key]
			if !ok || owned != grant {
				return fmt.Errorf("lockmgr: transaction %d held map does not reference grant on %q",
					grant.txn.id, key)
			}
		}
		if xHolders > 1 {
			return fmt.Errorf("lockmgr: %d exclusive holders on key %q", xHolders, key)
		}
		if xHolders == 1 && len(ks.granted) != 1 {
			return fmt.Errorf("lockmgr: exclusive holder coexists with %d shared holders on %q",
				len(ks.granted)-1, key)
		}

		for index, req := range ks.queue {
			if req.granted || req.aborted {
				return fmt.Errorf("lockmgr: terminal request at queue position %d on %q", index, key)
			}
			if req.txn == nil || req.key != key {
				return fmt.Errorf("lockmgr: malformed queued request at %q[%d]", key, index)
			}
			if req.txn.pending != req {
				return fmt.Errorf("lockmgr: queued request on %q is not the pending request of txn %d",
					key, req.txn.id)
			}
			if req.upgrade {
				if req.base == nil {
					return fmt.Errorf("lockmgr: upgrade request on %q has no base", key)
				}
				if req.base.key != key || req.base.txn != req.txn {
					return fmt.Errorf("lockmgr: upgrade base mismatch on %q", key)
				}
				found := false
				for _, grant := range ks.granted {
					if grant == req.base {
						found = true
						break
					}
				}
				if !found {
					return fmt.Errorf("lockmgr: upgrade base grant missing on %q", key)
				}
			}
		}
	}

	for id, txn := range m.txns {
		if txn.id != id {
			return fmt.Errorf("lockmgr: txn map key %d does not match txn id %d", id, txn.id)
		}
		for heldKey, grant := range txn.held {
			ks := m.keys[heldKey]
			if ks == nil {
				return fmt.Errorf("lockmgr: txn %d holds %q but key state is missing", id, heldKey)
			}
			found := false
			for _, candidate := range ks.granted {
				if candidate == grant {
					found = true
					break
				}
			}
			if !found {
				return fmt.Errorf("lockmgr: txn %d held grant on %q is not in granted list", id, heldKey)
			}
		}
		if txn.state == StateActive && txn.pending != nil {
			req := txn.pending
			ks := m.keys[req.key]
			if ks == nil {
				if req.granted {
					continue
				}
				return fmt.Errorf("lockmgr: txn %d pending request references missing key %q", id, req.key)
			}
			queued := false
			for _, candidate := range ks.queue {
				if candidate == req {
					queued = true
					break
				}
			}
			if !queued && !req.granted {
				return fmt.Errorf("lockmgr: txn %d pending request is neither queued nor granted on %q",
					id, req.key)
			}
		}
	}
	return nil
}
