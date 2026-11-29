package rangelease

import "errors"

var (
	// ErrRangeNotFound is returned when a range ID is not present.
	ErrRangeNotFound = errors.New("rangelease: range not found")
	// ErrKeyOutOfBounds is returned for a key outside [MinKey, MaxKey).
	ErrKeyOutOfBounds = errors.New("rangelease: key outside configured keyspace")
	// ErrInvalidRange is returned when a range's boundaries are malformed.
	ErrInvalidRange = errors.New("rangelease: invalid range")
	// ErrRangeCoverage is returned when the range table is not a single,
	// gapless, non-overlapping cover of [MinKey, MaxKey).
	ErrRangeCoverage = errors.New("rangelease: range table does not exactly cover keyspace")
	// ErrRangeOverlap is returned when two ranges overlap.
	ErrRangeOverlap = errors.New("rangelease: ranges overlap")
	// ErrRangeGap is returned when adjacent ranges do not share a boundary.
	ErrRangeGap = errors.New("rangelease: ranges have a gap")
	// ErrInvalidReplicaSet is returned for an empty, duplicate, or otherwise
	// malformed replica set.
	ErrInvalidReplicaSet = errors.New("rangelease: invalid replica set")
	// ErrReplicaNotInRange is returned when a replica is not a member.
	ErrReplicaNotInRange = errors.New("rangelease: replica is not in range")

	// ErrInvalidLease is returned for malformed lease parameters.
	ErrInvalidLease = errors.New("rangelease: invalid lease")
	// ErrLeaseOverlap is returned when a lease would overlap a lease held by a
	// different replica.
	ErrLeaseOverlap = errors.New("rangelease: lease overlaps another replica's lease")
	// ErrLeaseExpired is returned when the lease is not valid at the requested
	// logical time.
	ErrLeaseExpired = errors.New("rangelease: lease expired")
	// ErrNoLeaseholder is returned when a range has no lease.
	ErrNoLeaseholder = errors.New("rangelease: range has no leaseholder")
	// ErrNotLeaseholder is returned when an operation requiring the leaseholder
	// is sent to a different replica.
	ErrNotLeaseholder = errors.New("rangelease: replica is not the leaseholder")
	// ErrLeaseNotHeld is returned when a transfer source does not match the
	// current leaseholder.
	ErrLeaseNotHeld = errors.New("rangelease: transfer source is not the leaseholder")
	// ErrStaleEpoch is returned when an epoch-based lease has a non-increasing
	// epoch.
	ErrStaleEpoch = errors.New("rangelease: stale lease epoch")
	// ErrLeaseConflict is returned when two ranges cannot be merged because
	// their leases cannot be represented by one safe lease.
	ErrLeaseConflict = errors.New("rangelease: incompatible leases")

	// ErrSplitKeyOutOfRange is returned when a split key is not strictly inside
	// a range.
	ErrSplitKeyOutOfRange = errors.New("rangelease: split key is not inside range")
	// ErrRangesNotAdjacent is returned when a merge is attempted on ranges that
	// are not adjacent in the route table.
	ErrRangesNotAdjacent = errors.New("rangelease: ranges are not adjacent")
	// ErrReplicaSetsMismatch is returned when a merge is attempted on ranges
	// whose replica sets are not identical.
	ErrReplicaSetsMismatch = errors.New("rangelease: replica sets differ")

	// ErrClosedTimestampRegression is returned when a closed timestamp moves
	// backwards.
	ErrClosedTimestampRegression = errors.New("rangelease: closed timestamp regression")
	// ErrWriteBelowClosedTimestamp is returned in strict write mode when a
	// write timestamp is not strictly greater than the closed timestamp.
	ErrWriteBelowClosedTimestamp = errors.New("rangelease: write timestamp is not after closed timestamp")
	// ErrWriteOutsideRange is returned when a write key is outside the selected
	// range.
	ErrWriteOutsideRange = errors.New("rangelease: write key is outside range")
	// ErrTimestampOverflow is returned when a timestamp cannot be advanced.
	ErrTimestampOverflow = errors.New("rangelease: timestamp overflow")
	// ErrInvalidTimestamp is returned for a negative timestamp.
	ErrInvalidTimestamp = errors.New("rangelease: invalid timestamp")
	// ErrRedirectToLeaseholder tells a client to retry a follower read at the
	// range's leaseholder.
	ErrRedirectToLeaseholder = errors.New("rangelease: redirect to leaseholder")
)

// ErrFollowerNotCaughtUp is an alias for ErrRedirectToLeaseholder, returned
// when a follower has not applied through the requested read timestamp.
var ErrFollowerNotCaughtUp = ErrRedirectToLeaseholder
