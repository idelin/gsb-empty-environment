package pgmvcc

// CommandId identifies a command within a transaction.  Command ids do not
// wrap within a single transaction.
type CommandId uint32

const (
	// FirstCommandId is the first command id in a transaction.
	FirstCommandId CommandId = 0
	// InvalidCommandId is larger than every valid command id.
	InvalidCommandId CommandId = ^CommandId(0)
)

// Snapshot is an MVCC snapshot.
//
// Xmin is the oldest transaction that was in progress when the snapshot was
// taken.  Xmax is one past the newest transaction id assigned at that moment,
// and Xip contains the in-progress transactions in [Xmin, Xmax).  CurCID is
// the command id of the command that took the snapshot; changes made by
// commands with id >= CurCID are not visible to it.
type Snapshot struct {
	Xmin   TransactionId
	Xmax   TransactionId
	Xip    []TransactionId
	CurCID CommandId
}

// NewSnapshot creates a snapshot and takes a defensive copy of xip.
func NewSnapshot(xmin, xmax TransactionId, xip []TransactionId, curCID CommandId) *Snapshot {
	copied := append([]TransactionId(nil), xip...)
	return &Snapshot{Xmin: xmin, Xmax: xmax, Xip: copied, CurCID: curCID}
}

// Clone returns an independent copy of the snapshot.
func (snapshot *Snapshot) Clone() *Snapshot {
	if snapshot == nil {
		return nil
	}
	return NewSnapshot(snapshot.Xmin, snapshot.Xmax, snapshot.Xip, snapshot.CurCID)
}

// XidInProgress reports whether xid was in progress according to snapshot.
// Special transaction ids are never members of the in-progress set.
func (snapshot *Snapshot) XidInProgress(xid TransactionId) bool {
	return XidInMVCCSnapshot(xid, snapshot)
}

// XidInMVCCSnapshot reports whether xid was in progress when snapshot was
// taken.  The comparison is wrap-aware, so snapshots straddling the
// 0xffffffff -> 3 boundary work normally.
func XidInMVCCSnapshot(xid TransactionId, snapshot *Snapshot) bool {
	if snapshot == nil || !xid.IsNormal() {
		return false
	}
	if snapshot.Xmin.IsNormal() && XidPrecedes(xid, snapshot.Xmin) {
		return false
	}
	if snapshot.Xmax.IsNormal() && !XidPrecedes(xid, snapshot.Xmax) {
		return true
	}
	for _, inProgress := range snapshot.Xip {
		if inProgress == xid {
			return true
		}
	}
	return false
}

// TransactionContext identifies the transaction currently executing.  SubXids
// contains subtransactions that are still active and belong to the same
// top-level transaction.  The CLOG status still takes precedence: a
// subtransaction recorded as ABORTED is never treated as current.
type TransactionContext struct {
	CurrentXid TransactionId
	SubXids    []TransactionId
}

// TxContext is a shorter alias for TransactionContext.
type TxContext = TransactionContext

// IsCurrent reports whether xid belongs to the currently executing top-level
// transaction or one of its active subtransactions.
func (tx *TransactionContext) IsCurrent(xid TransactionId) bool {
	if tx == nil || !xid.IsNormal() {
		return false
	}
	if tx.CurrentXid == xid {
		return true
	}
	for _, subXid := range tx.SubXids {
		if subXid == xid {
			return true
		}
	}
	return false
}
