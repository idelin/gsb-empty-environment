package pgmvcc

// InfoMask is the tuple-header visibility hint bit set.
type InfoMask uint32

const (
	// XMIN_FROZEN marks the inserting transaction as permanently frozen.
	XMIN_FROZEN InfoMask = 1 << iota
	// XMIN_INVALID marks a tuple header whose xmin is not usable.
	XMIN_INVALID
	// XMAX_INVALID marks a tuple header whose xmax is not usable.
	XMAX_INVALID
	// XMAX_IS_LOCK_ONLY means xmax only represents row locks, not deletion.
	XMAX_IS_LOCK_ONLY
	// XMAX_IS_MULTI means the xmax field is a MultiXactId, not a TransactionId.
	XMAX_IS_MULTI
)

const (
	XminFrozen     = XMIN_FROZEN
	XminInvalid    = XMIN_INVALID
	XmaxInvalid    = XMAX_INVALID
	XmaxIsLockOnly = XMAX_IS_LOCK_ONLY
	XmaxIsMulti    = XMAX_IS_MULTI
)

// Has reports whether all bits in mask are set.
func (infomask InfoMask) Has(mask InfoMask) bool {
	return infomask&mask == mask
}

// HeapTupleHeader is the subset of a heap tuple header that participates in
// MVCC visibility and VACUUM.
//
// Xmax is either a TransactionId or, when XMAX_IS_MULTI is set, a
// MultiXactId.  Cmin is the command id that created the tuple and Cmax is the
// command id that deleted or updated it; both are only consulted when the
// corresponding xid belongs to the currently executing transaction.
type HeapTupleHeader struct {
	Xmin     TransactionId
	Xmax     TransactionId
	Cmin     CommandId
	Cmax     CommandId
	Infomask InfoMask
}

// NewHeapTupleHeader creates an inserted tuple header with the given insert
// command id.
func NewHeapTupleHeader(xmin, xmax TransactionId, cid CommandId, infomask InfoMask) HeapTupleHeader {
	return HeapTupleHeader{
		Xmin:     xmin,
		Xmax:     xmax,
		Cmin:     cid,
		Infomask: infomask,
	}
}

// Has reports whether all bits in mask are set.
func (header *HeapTupleHeader) Has(mask InfoMask) bool {
	return header != nil && header.Infomask.Has(mask)
}

// IsXminFrozen reports whether the inserting transaction is frozen, either by
// the XMIN_FROZEN hint bit or by the xmin value itself.
func (header *HeapTupleHeader) IsXminFrozen() bool {
	return header != nil &&
		(header.Infomask.Has(XMIN_FROZEN) || header.Xmin == FrozenTransactionId)
}

// Freeze replaces xmin with FrozenTransactionId and sets XMIN_FROZEN.
func (header *HeapTupleHeader) Freeze() {
	if header == nil {
		return
	}
	header.Xmin = FrozenTransactionId
	header.Infomask |= XMIN_FROZEN
}

// ClearXmax removes deletion/lock information from the tuple header.
func (header *HeapTupleHeader) ClearXmax() {
	if header == nil {
		return
	}
	header.Xmax = InvalidTransactionId
	header.Cmax = FirstCommandId
	header.Infomask &^= XMAX_IS_MULTI | XMAX_IS_LOCK_ONLY | XMAX_INVALID
}

// HeapTuple is a heap tuple with an optional payload.  VACUUM preserves the
// payload of every tuple it keeps.
type HeapTuple struct {
	Header HeapTupleHeader
	Data   []byte
}

// NewHeapTuple wraps a header and payload.
func NewHeapTuple(header HeapTupleHeader, data []byte) HeapTuple {
	return HeapTuple{Header: header, Data: data}
}
