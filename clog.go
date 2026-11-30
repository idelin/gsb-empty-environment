package pgmvcc

// XidStatus is the commit-log state of a transaction.
type XidStatus uint8

const (
	// IN_PROGRESS means the transaction has not yet committed or aborted.
	IN_PROGRESS XidStatus = iota
	// COMMITTED means the transaction committed.
	COMMITTED
	// ABORTED means the transaction (or subtransaction) aborted.
	ABORTED
)

const (
	TransactionStatusInProgress = IN_PROGRESS
	TransactionStatusCommitted  = COMMITTED
	TransactionStatusAborted    = ABORTED

	XidStatusInProgress = IN_PROGRESS
	XidStatusCommitted  = COMMITTED
	XidStatusAborted    = ABORTED
)

func (status XidStatus) String() string {
	switch status {
	case IN_PROGRESS:
		return "IN_PROGRESS"
	case COMMITTED:
		return "COMMITTED"
	case ABORTED:
		return "ABORTED"
	default:
		return "UNKNOWN"
	}
}

// CLOG is the transaction commit-log lookup interface.
type CLOG interface {
	GetStatus(xid TransactionId) XidStatus
}

// CLOGMap is a small in-memory CLOG implementation.  Unknown transaction ids
// are reported as IN_PROGRESS; callers should populate every xid that can
// occur in a tuple header.
type CLOGMap map[TransactionId]XidStatus

// NewCLOG returns an empty in-memory commit log.
func NewCLOG() CLOGMap {
	return make(CLOGMap)
}

// GetStatus implements CLOG.
func (clog CLOGMap) GetStatus(xid TransactionId) XidStatus {
	if status, ok := clog[xid]; ok {
		return status
	}
	if xid == FrozenTransactionId || xid == BootstrapTransactionId {
		return COMMITTED
	}
	return IN_PROGRESS
}

// SetStatus records a transaction status.
func (clog CLOGMap) SetStatus(xid TransactionId, status XidStatus) {
	clog[xid] = status
}

// Commit records a committed transaction.
func (clog CLOGMap) Commit(xid TransactionId) {
	clog[xid] = COMMITTED
}

// Abort records an aborted transaction or aborted subtransaction.
func (clog CLOGMap) Abort(xid TransactionId) {
	clog[xid] = ABORTED
}
