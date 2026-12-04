package lockmgr

import (
	"context"
	"errors"
)

// Txn is a transaction handle bound to a Manager. A Txn has a globally
// unique, immutable timestamp assigned at Begin (Older < Younger). After a
// protocol abort, Restart reactivates the same handle while preserving the
// timestamp, which is the Wait-Die/Wound-Wait anti-starvation mechanism.
//
// A Txn is intended to be driven by a single goroutine: Lock calls are
// synchronous and a transaction issues at most one outstanding lock request
// at a time. The Manager itself is safe for concurrent use across many
// transactions.
type Txn struct {
	mgr *Manager

	id uint64
	ts uint64

	state  TxnState
	reason AbortReason
	cause  error

	// held maps a key to the granted request representing the transaction's
	// current lock on that key. For an upgrade the same request pointer is
	// retained while its mode flips from Shared to Exclusive.
	held map[string]*request

	// pending is the request currently blocked in Lock, if any.
	pending *request

	// attempts counts Restart calls (the initial attempt is zero).
	attempts int
}

// Begin starts a new transaction and assigns it the next global timestamp.
func (m *Manager) Begin() *Txn {
	m.mu.Lock()
	defer m.mu.Unlock()

	m.nextTS++
	txn := &Txn{
		mgr:   m,
		id:    m.nextTS,
		ts:    m.nextTS,
		state: StateActive,
		held:  make(map[string]*request),
	}
	m.txns[txn.id] = txn
	m.stats.Started++
	return txn
}

// ID returns the unique transaction identifier (equal to its timestamp).
func (t *Txn) ID() uint64 { return t.id }

// Timestamp returns the immutable global ordering timestamp. It stays unchanged
// across Restart retries.
func (t *Txn) Timestamp() uint64 { return t.ts }

// Attempts returns the number of Restart retries performed so far.
func (t *Txn) Attempts() int {
	t.mgr.mu.Lock()
	defer t.mgr.mu.Unlock()
	return t.attempts
}

// State returns the current lifecycle state.
func (t *Txn) State() TxnState {
	t.mgr.mu.Lock()
	defer t.mgr.mu.Unlock()
	return t.state
}

// AbortReason returns the reason the transaction was aborted (AbortNone
// while active/committed).
func (t *Txn) AbortReason() AbortReason {
	t.mgr.mu.Lock()
	defer t.mgr.mu.Unlock()
	return t.reason
}

// Lock acquires mode on key for the transaction, honoring reentrancy and
// upgrade:
//
//   - repeated Shared acquisition on a key already held Shared is a no-op;
//   - a transaction already holding Exclusive may re-acquire either mode;
//   - Lock(Exclusive) on a key held Shared upgrades S -> X; the upgrade
//     request is queued at the head and is resolved by the timestamp
//     protocol together with concurrent upgrades;
//   - otherwise the request joins the per-key FIFO queue and is granted when
//     compatible.
//
// The call blocks until the lock is granted, the transaction is aborted by
// the protocol (returning an error wrapping ErrAborted), or ctx is
// cancelled (the withdrawn request is removed; existing locks are retained
// because Strict 2PL release happens only at Commit/Abort).
func (t *Txn) Lock(ctx context.Context, key string, mode Mode) error {
	if ctx == nil {
		ctx = context.Background()
	}
	if !mode.Valid() {
		return ErrInvalidMode
	}

	m := t.mgr
	m.mu.Lock()

	if t.state != StateActive {
		err := t.terminalErrorLocked()
		m.mu.Unlock()
		return err
	}

	// Reentrant fast paths.
	if held, ok := t.held[key]; ok {
		switch {
		case held.mode == Exclusive:
			// X dominates S; re-entering with S or X needs no new request.
			m.stats.LockRequests++
			m.mu.Unlock()
			return nil
		case mode == Shared:
			// Already holds S.
			m.stats.LockRequests++
			m.mu.Unlock()
			return nil
		case mode == Exclusive && held.mode == Shared:
			// Fall through to the upgrade path below.
		}
	}

	ks := m.keyStateLocked(key)
	req := &request{
		key:  key,
		txn:  t,
		mode: mode,
		wake: make(chan struct{}),
	}
	if held, ok := t.held[key]; ok && mode == Exclusive && held.mode == Shared {
		req.upgrade = true
		req.base = held
	}

	t.pending = req
	m.stats.LockRequests++
	m.enqueueLocked(ks, req)
	if depth := len(ks.queue); depth > m.stats.MaxQueueDepth {
		m.stats.MaxQueueDepth = depth
	}

	m.scheduleKeyLocked(ks)

	// Scheduling may grant req, abort this transaction (Die), or preempt
	// this transaction via a wound cascade triggered by another queued
	// request. Transaction state is authoritative over a stale grant flag.
	if t.state != StateActive {
		t.pending = nil
		err := t.terminalErrorLocked()
		m.mu.Unlock()
		return err
	}
	if req.granted {
		t.pending = nil
		m.mu.Unlock()
		return nil
	}
	if req.aborted {
		t.pending = nil
		if req.err != nil {
			err := req.err
			m.mu.Unlock()
			return err
		}
		err := t.terminalErrorLocked()
		m.mu.Unlock()
		return err
	}

	m.stats.Waits++
	wake := req.wake
	m.mu.Unlock()

	select {
	case <-wake:
	case <-ctx.Done():
	}

	m.mu.Lock()
	defer m.mu.Unlock()

	// The transaction may have been wounded/died while the request was in
	// flight (including a grant that was immediately preempted before the
	// caller observed it). The transaction-level state is authoritative.
	if t.state != StateActive {
		t.pending = nil
		return t.terminalErrorLocked()
	}
	if req.granted {
		t.pending = nil
		return nil
	}
	if req.aborted {
		t.pending = nil
		if req.err != nil {
			return req.err
		}
		return t.terminalErrorLocked()
	}

	// Context cancellation with the request still queued: withdraw it and
	// let the queue advance. The transaction keeps its previously held locks.
	if err := ctx.Err(); err != nil {
		m.removeQueueRequestLocked(ks, req)
		if t.pending == req {
			t.pending = nil
		}
		m.scheduleKeyLocked(ks)
		return err
	}

	// A wake channel is closed only on a terminal transition, so reaching
	// here indicates an internal inconsistency; treat it as not-active.
	t.pending = nil
	return ErrTxnNotActive
}

// LockShared is Lock with ModeShared.
func (t *Txn) LockShared(ctx context.Context, key string) error {
	return t.Lock(ctx, key, Shared)
}

// LockExclusive is Lock with ModeExclusive.
func (t *Txn) LockExclusive(ctx context.Context, key string) error {
	return t.Lock(ctx, key, Exclusive)
}

// Upgrade converts a Shared lock already held on key into an Exclusive lock
// (S -> X). It is equivalent to Lock(ctx, key, Exclusive) for a transaction
// currently holding Shared on key.
func (t *Txn) Upgrade(ctx context.Context, key string) error {
	return t.Lock(ctx, key, Exclusive)
}

// Commit ends the transaction successfully and releases all of its held
// locks at once (Strict 2PL), precisely waking compatible queued requests.
// It returns the protocol abort error if the transaction was aborted while
// running.
func (t *Txn) Commit() error {
	m := t.mgr
	m.mu.Lock()
	defer m.mu.Unlock()

	if t.state == StateCommitted {
		return ErrTxnCommitted
	}
	if t.state == StateAborted {
		return t.terminalErrorLocked()
	}

	affected := m.releaseHeldLocked(t)
	t.state = StateCommitted
	t.pending = nil
	m.stats.Committed++

	for _, ks := range affected {
		m.scheduleKeyLocked(ks)
	}
	return nil
}

// Abort ends the transaction unsuccessfully and releases all held locks and
// removes any outstanding queue request.
func (t *Txn) Abort() error {
	m := t.mgr
	m.mu.Lock()
	defer m.mu.Unlock()

	if t.state == StateCommitted {
		return ErrTxnCommitted
	}
	if t.state == StateAborted {
		return t.terminalErrorLocked()
	}
	m.abortTxnLocked(t, AbortUser, "")
	return nil
}

// Restart reactivates an aborted transaction handle for a retry while
// preserving its original timestamp (and id). All prior locks and queue
// entries were already removed by the abort path. It returns an error if the
// transaction is still active or already committed.
func (t *Txn) Restart() error {
	m := t.mgr
	m.mu.Lock()
	defer m.mu.Unlock()

	if t.state == StateActive {
		return errors.Join(ErrTxnNotActive, errors.New("restart on active transaction"))
	}
	if t.state == StateCommitted {
		return ErrTxnCommitted
	}

	t.state = StateActive
	t.reason = AbortNone
	t.cause = nil
	t.held = make(map[string]*request)
	t.pending = nil
	t.attempts++
	return nil
}

// terminalErrorLocked returns the error a finished transaction should report
// to a caller. The caller holds m.mu.
func (t *Txn) terminalErrorLocked() error {
	if t.state == StateAborted && t.cause != nil {
		return t.cause
	}
	if t.state == StateCommitted {
		return ErrTxnCommitted
	}
	return ErrTxnNotActive
}

// Run executes fn as a Strict 2PL transaction against m. If fn (or Commit)
// returns an error wrapping ErrAborted, the same transaction handle is
// restarted with its original timestamp and fn is invoked again. The loop
// stops on context cancellation or any non-abort error. fn must be safe to
// re-execute on retry.
func (m *Manager) Run(ctx context.Context, fn func(txn *Txn) error) error {
	if ctx == nil {
		ctx = context.Background()
	}
	txn := m.Begin()
	for {
		if err := ctx.Err(); err != nil {
			return err
		}
		err := fn(txn)
		if err == nil {
			err = txn.Commit()
		}
		if err == nil {
			return nil
		}
		if !errors.Is(err, ErrAborted) {
			return err
		}
		if restartErr := txn.Restart(); restartErr != nil {
			return restartErr
		}
	}
}
