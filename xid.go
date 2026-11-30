package pgmvcc

import (
	"fmt"
	"math"
)

// TransactionId is PostgreSQL's 32-bit, modulo-2^32 transaction identifier.
//
// The numeric range 3..0xffffffff is used for ordinary transactions.  The
// values 0, 1 and 2 are reserved for Invalid, Bootstrap and Frozen
// respectively and are never assigned to a new transaction.
type TransactionId uint32

const (
	// InvalidTransactionId is the null transaction identifier.
	InvalidTransactionId TransactionId = 0
	// BootstrapTransactionId is used by the initial bootstrap catalog rows.
	BootstrapTransactionId TransactionId = 1
	// FrozenTransactionId is older than every ordinary transaction id.
	FrozenTransactionId TransactionId = 2
	// FirstNormalTransactionId is the first ordinary transaction id.
	FirstNormalTransactionId TransactionId = 3
)

// IsNormal reports whether xid is in the ordinary 3..0xffffffff range.
func (xid TransactionId) IsNormal() bool {
	return xid >= FirstNormalTransactionId
}

// IsSpecial reports whether xid is Invalid, Bootstrap or Frozen.
func (xid TransactionId) IsSpecial() bool {
	return xid < FirstNormalTransactionId
}

// XidPrecedes implements PostgreSQL's circular transaction id comparison.
//
// Ordinary transaction ids are compared in modulo-2^32 half-space: a precedes
// b when a-b, interpreted as an unsigned distance, lies in the upper half of
// the circle (2^31+1 .. 2^32-1), or (int32)(a-b) is negative for ids that are
// not exactly opposite.
// Exactly opposite ids are ambiguous on a circle; this implementation
// resolves that boundary conservatively, so neither id precedes the other.
//
// Reserved ids are ordered numerically and are always older than ordinary ids
// in the direction that matters for freezing: Frozen (2) precedes every normal
// xid, and no normal xid precedes Frozen.  This keeps frozen rows visible no
// matter where the wrap boundary currently is.
func XidPrecedes(a, b TransactionId) bool {
	if a == b {
		return false
	}
	if !a.IsNormal() || !b.IsNormal() {
		return a < b
	}
	distance := uint32(a - b)
	return distance > 1<<31
}

// XidPrecedesOrEqual reports whether a precedes b or is equal to b.
func XidPrecedesOrEqual(a, b TransactionId) bool {
	return a == b || XidPrecedes(a, b)
}

// XidAge returns the number of transaction ids from old to current, modulo
// 2^32.  When old is ahead of current in circular order, the result is the
// wrapped distance (a value greater than 2^31).
func XidAge(current, old TransactionId) uint32 {
	return uint32(current - old)
}

// XidNext returns the next assignable transaction id.  The reserved values
// 0, 1 and 2 are skipped, therefore 0xffffffff is followed by 3.
func XidNext(xid TransactionId) TransactionId {
	next := xid + 1
	if next < FirstNormalTransactionId {
		next = FirstNormalTransactionId
	}
	return next
}

// XidPredecessor returns the previous assignable transaction id.  The
// predecessor of 3 is 0xffffffff.  For reserved ids, the predecessor is
// InvalidTransactionId.
func XidPredecessor(xid TransactionId) TransactionId {
	if xid < FirstNormalTransactionId {
		return InvalidTransactionId
	}
	if xid == FirstNormalTransactionId {
		return ^TransactionId(0)
	}
	return xid - 1
}

// ComputeFreezeLimit returns the exclusive freeze cutoff for a VACUUM run.
// Transaction ids strictly older than the limit may be frozen.
func ComputeFreezeLimit(oldestXmin TransactionId, freezeMaxAge uint32) TransactionId {
	return TransactionId(uint32(oldestXmin) - freezeMaxAge)
}

// MultiXactId identifies a MultiXact member list.
type MultiXactId uint32

const (
	// InvalidMultiXactId is the null MultiXact identifier.
	InvalidMultiXactId MultiXactId = 0
	// FirstNormalMultiXactId is the first usable MultiXact identifier.
	FirstNormalMultiXactId MultiXactId = 1
)

// IsValid reports whether mxid is not the invalid MultiXact id.
func (mxid MultiXactId) IsValid() bool {
	return mxid != InvalidMultiXactId
}

// MultiXactIdPrecedes compares MultiXact ids with the same modulo-2^32
// half-space rule used for transaction ids.  Invalid is older than every
// valid MultiXact id.
func MultiXactIdPrecedes(a, b MultiXactId) bool {
	if a == b {
		return false
	}
	if !a.IsValid() || !b.IsValid() {
		return a < b
	}
	distance := uint32(a - b)
	return distance > 1<<31
}

// MultiXactIdAge returns the circular distance from old to current.
func MultiXactIdAge(current, old MultiXactId) uint32 {
	return uint32(current - old)
}

// NextMultiXactId returns the next valid MultiXact id, wrapping to 1.
func NextMultiXactId(mxid MultiXactId) MultiXactId {
	next := mxid + 1
	if next == InvalidMultiXactId {
		next = FirstNormalMultiXactId
	}
	return next
}

// MaxTransactionId is the largest representable transaction id.
const MaxTransactionId = TransactionId(math.MaxUint32)

func (xid TransactionId) String() string {
	switch xid {
	case InvalidTransactionId:
		return "Invalid"
	case BootstrapTransactionId:
		return "Bootstrap"
	case FrozenTransactionId:
		return "Frozen"
	default:
		return fmt.Sprintf("%d", uint32(xid))
	}
}
