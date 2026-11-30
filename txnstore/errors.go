package txnstore

import "fmt"

// PushAbortError explains why a conflict owner was force-aborted by a
// higher-priority pusher.
type PushAbortError struct {
	Pusher TxnID
	Owner  TxnID
	Key    string
	Reason string
}

func (e *PushAbortError) Error() string {
	return fmt.Sprintf("txnstore: txn %s force-aborted by pusher %s on key %q (%s)",
		e.Owner, e.Pusher, e.Key, e.Reason)
}

// DeadlockError explains that a transaction was killed to break a
// wait-for graph cycle.
type DeadlockError struct {
	Victim TxnID
}

func (e *DeadlockError) Error() string {
	return fmt.Sprintf("txnstore: txn %s aborted to break a deadlock cycle", e.Victim)
}

func newPushAbortError(pusher, owner *Transaction, key, reason string) error {
	return &PushAbortError{Pusher: pusher.id, Owner: owner.id, Key: key, Reason: reason}
}

func newDeadlockError(victim TxnID) error {
	return &DeadlockError{Victim: victim}
}
