package zab

import (
	"errors"
	"fmt"
	"math"
)

// EpochBits is the width of the high-order epoch field in a Zab ZXID.
const EpochBits = 32

// EpochCounterMask masks the low 32-bit counter field.
const EpochCounterMask ZXID = math.MaxUint32

// ZXID is the globally ordered Zab transaction identifier. The high 32 bits
// are the leader epoch and the low 32 bits are the counter within that epoch.
type ZXID uint64

// InvalidZXID is the zero value. Epoch zero and counter zero are reserved for
// the initial/empty boundary and are not valid transaction identifiers.
const InvalidZXID ZXID = 0

var (
	// ErrEpochOverflow is returned when no larger uint32 epoch can be represented.
	ErrEpochOverflow = errors.New("zab: epoch overflow")
	// ErrCounterOverflow is returned when the low 32-bit counter is exhausted.
	ErrCounterOverflow = errors.New("zab: zxid counter overflow")
)

// NewZXID packs an epoch and an epoch-local counter into a 64-bit ZXID.
func NewZXID(epoch, counter uint32) ZXID {
	return ZXID(uint64(epoch)<<EpochBits | uint64(counter))
}

// PackZXID is an explicit alias for NewZXID.
func PackZXID(epoch, counter uint32) ZXID {
	return NewZXID(epoch, counter)
}

// Epoch returns the high 32-bit epoch.
func (z ZXID) Epoch() uint32 {
	return uint32(z >> EpochBits)
}

// Counter returns the low 32-bit epoch-local counter.
func (z ZXID) Counter() uint32 {
	return uint32(z & EpochCounterMask)
}

// IsEpochBoundary reports whether the low counter is zero. An epoch boundary
// such as NewZXID(3, 0) names the start of epoch 3 rather than a transaction.
func (z ZXID) IsEpochBoundary() bool {
	return z.Counter() == 0
}

// ValidTransaction reports whether z identifies a real transaction.
func (z ZXID) ValidTransaction() bool {
	return z.Epoch() != 0 && z.Counter() != 0
}

// CompareZXID returns -1, 0, or 1 according to the total ZXID order. Because
// the epoch occupies the high bits, epoch boundaries and counters retain the
// required monotonic order across leader changes.
func CompareZXID(left, right ZXID) int {
	switch {
	case left < right:
		return -1
	case left > right:
		return 1
	default:
		return 0
	}
}

// NextZXID returns the next counter in the same epoch.
func NextZXID(z ZXID) (ZXID, error) {
	if z.Counter() == math.MaxUint32 {
		return InvalidZXID, ErrCounterOverflow
	}
	return NewZXID(z.Epoch(), z.Counter()+1), nil
}

// NextEpochBoundary returns NewZXID(epoch+1, 0).
func NextEpochBoundary(epoch uint32) (ZXID, error) {
	if epoch == math.MaxUint32 {
		return InvalidZXID, ErrEpochOverflow
	}
	return NewZXID(epoch+1, 0), nil
}

// String renders both fields and the raw integer for diagnostics.
func (z ZXID) String() string {
	return fmt.Sprintf("ZXID(epoch=%d,counter=%d,raw=0x%016x)", z.Epoch(), z.Counter(), uint64(z))
}
