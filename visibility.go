package pgmvcc

// MVCCVisibility bundles the two catalogs required to resolve tuple
// visibility.  Either field may be nil; an unavailable MultiXact or CLOG
// entry is treated conservatively as not proving a deletion.
type MVCCVisibility struct {
	CLOG       CLOG
	MultiXacts MultiXactStore
}

// HeapTupleSatisfiesMVCC reports whether a heap tuple is visible to snapshot
// under PostgreSQL MVCC rules.
//
// clog supplies transaction commit states, multiXacts resolves an xmax marked
// XMAX_IS_MULTI, and tx identifies the currently executing transaction (nil
// when the caller is not inside a transaction).  The snapshot's CurCID is used
// to distinguish commands before and after the snapshot was taken.
func HeapTupleSatisfiesMVCC(
	header *HeapTupleHeader,
	snapshot *Snapshot,
	clog CLOG,
	multiXacts MultiXactStore,
	tx *TransactionContext,
) bool {
	visibility := MVCCVisibility{CLOG: clog, MultiXacts: multiXacts}
	return visibility.HeapTupleSatisfiesMVCC(header, snapshot, tx)
}

// HeapTupleSatisfiesMVCC is the method form of the visibility check.
func (visibility MVCCVisibility) HeapTupleSatisfiesMVCC(
	header *HeapTupleHeader,
	snapshot *Snapshot,
	tx *TransactionContext,
) bool {
	if header == nil || snapshot == nil {
		return false
	}
	if !visibility.xminVisible(header, snapshot, tx) {
		return false
	}
	return !visibility.xmaxDeletes(header, snapshot, tx)
}

// Visible is a convenience method for a wrapped heap tuple.
func (tuple *HeapTuple) Visible(
	snapshot *Snapshot,
	clog CLOG,
	multiXacts MultiXactStore,
	tx *TransactionContext,
) bool {
	if tuple == nil {
		return false
	}
	return HeapTupleSatisfiesMVCC(&tuple.Header, snapshot, clog, multiXacts, tx)
}

// Visible is a convenience method for a bare tuple header.
func (header *HeapTupleHeader) Visible(
	snapshot *Snapshot,
	clog CLOG,
	multiXacts MultiXactStore,
	tx *TransactionContext,
) bool {
	return HeapTupleSatisfiesMVCC(header, snapshot, clog, multiXacts, tx)
}

func (visibility MVCCVisibility) xminVisible(
	header *HeapTupleHeader,
	snapshot *Snapshot,
	tx *TransactionContext,
) bool {
	if header.Infomask.Has(XMIN_INVALID) {
		return false
	}
	if header.IsXminFrozen() {
		return true
	}

	xmin := header.Xmin
	if xmin == InvalidTransactionId {
		return false
	}
	if xmin == BootstrapTransactionId {
		return true
	}

	status := visibility.xidStatus(xmin)
	if tx.IsCurrent(xmin) {
		// An aborted subtransaction's writes must never become visible just
		// because its parent is still running.
		if status == ABORTED {
			return false
		}
		return header.Cmin < snapshot.CurCID
	}

	switch status {
	case COMMITTED:
		return !XidInMVCCSnapshot(xmin, snapshot)
	case IN_PROGRESS, ABORTED:
		return false
	default:
		return false
	}
}

func (visibility MVCCVisibility) xmaxDeletes(
	header *HeapTupleHeader,
	snapshot *Snapshot,
	tx *TransactionContext,
) bool {
	if header.Infomask.Has(XMAX_INVALID) {
		return false
	}
	if header.Infomask.Has(XMAX_IS_LOCK_ONLY) {
		return false
	}

	xmax := header.Xmax
	if xmax == InvalidTransactionId {
		return false
	}
	if header.Infomask.Has(XMAX_IS_MULTI) {
		return visibility.multiXactDeletes(header, snapshot, tx, MultiXactId(xmax))
	}

	// Bootstrap and Frozen are immortal and cannot delete a tuple.  A frozen
	// xmax is not produced by PostgreSQL; treating it as a no-op is the
	// conservative choice that cannot make historical rows disappear.
	if xmax == BootstrapTransactionId || xmax == FrozenTransactionId {
		return false
	}

	status := visibility.xidStatus(xmax)
	if tx.IsCurrent(xmax) {
		if status == ABORTED {
			return false
		}
		return header.Cmax < snapshot.CurCID
	}

	switch status {
	case COMMITTED:
		return !XidInMVCCSnapshot(xmax, snapshot)
	case IN_PROGRESS, ABORTED:
		return false
	default:
		return false
	}
}

func (visibility MVCCVisibility) multiXactDeletes(
	header *HeapTupleHeader,
	snapshot *Snapshot,
	tx *TransactionContext,
	mxid MultiXactId,
) bool {
	if visibility.MultiXacts == nil || !mxid.IsValid() {
		return false
	}
	members, ok := visibility.MultiXacts.GetMembers(mxid)
	if !ok {
		// Without the member list there is no proof of a visible deletion.
		// Keeping the tuple visible is safer than resurrecting or losing a
		// row based on a truncated catalog.
		return false
	}

	for _, member := range members {
		if !member.Xid.IsNormal() || !member.Status.IsUpdate() {
			continue
		}
		if visibility.multiMemberDeletes(header, snapshot, tx, member) {
			return true
		}
	}
	return false
}

func (visibility MVCCVisibility) multiMemberDeletes(
	header *HeapTupleHeader,
	snapshot *Snapshot,
	tx *TransactionContext,
	member MultiXactMember,
) bool {
	status := visibility.xidStatus(member.Xid)
	if tx.IsCurrent(member.Xid) {
		if status == ABORTED {
			return false
		}
		cid := member.CID
		if cid == FirstCommandId && header.Cmax != FirstCommandId {
			cid = header.Cmax
		}
		return cid < snapshot.CurCID
	}

	switch status {
	case COMMITTED:
		return !XidInMVCCSnapshot(member.Xid, snapshot)
	case IN_PROGRESS, ABORTED:
		return false
	default:
		return false
	}
}

func (visibility MVCCVisibility) xidStatus(xid TransactionId) XidStatus {
	if xid == FrozenTransactionId || xid == BootstrapTransactionId {
		return COMMITTED
	}
	if visibility.CLOG == nil {
		return IN_PROGRESS
	}
	return visibility.CLOG.GetStatus(xid)
}
