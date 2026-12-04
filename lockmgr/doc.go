// Package lockmgr implements a Strict Two-Phase Locking (Strict 2PL) lock
// manager for a database transaction manager using only the Go standard
// library.
//
// Deadlock prevention is provided by two timestamp-ordered protocols that
// can be selected per Manager and switched at runtime:
//
//   - Wait-Die (PolicyWaitDie): a request from an older transaction
//     (smaller unique timestamp) that conflicts with a younger holder waits;
//     a younger request that conflicts with an older holder aborts itself
//     immediately ("die"). The aborted transaction retries with its original
//     timestamp, so old transactions are never repeatedly killed and
//     starvation is avoided.
//
//   - Wound-Wait (PolicyWoundWait): an older requester that conflicts with a
//     younger holder preempts ("wounds") that younger transaction: all of
//     the victim's granted locks and queued requests are removed immediately
//     and compatible waiters are woken. A younger requester facing an older
//     holder simply waits.
//
// Because every wait/wound decision follows the global total order of
// timestamps (Older < Younger), wait-for cycles cannot form: no global wait
// graph or cycle detection is required.
//
// Locking is strict: every lock acquired by a transaction is retained until
// the transaction reaches Commit or Abort; the package exposes no per-key
// unlock operation.
//
// Typical usage:
//
//	mgr := lockmgr.NewManager(lockmgr.WaitDie)
//	tx := mgr.Begin()
//	err := tx.Lock(ctx, "account:42", lockmgr.Exclusive)
//	if errors.Is(err, lockmgr.ErrAborted) {
//	    _ = tx.Restart() // same timestamp, retry the whole transaction
//	    // ... re-run the transaction body ...
//	}
//	// ... read/write the protected resource ...
//	_ = tx.Commit() // releases every lock held by tx
package lockmgr
