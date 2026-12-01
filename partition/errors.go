package partition

import "errors"

var (
	// ErrNotFound indicates that a replica or partition member is unknown.
	ErrNotFound = errors.New("partition: replica not found")

	// ErrNotLeader indicates that the operation requires the current leader.
	ErrNotLeader = errors.New("partition: node is not the leader")

	// ErrStaleLeaderEpoch indicates a request carries an older leader epoch.
	ErrStaleLeaderEpoch = errors.New("partition: stale leader epoch")

	// ErrMinInSyncReplicas is returned when min.insync.replicas protects writes.
	ErrMinInSyncReplicas = errors.New("partition: min.insync.replicas not satisfied")

	// ErrCandidateNotInISR rejects a non-ISR safe election.
	ErrCandidateNotInISR = errors.New("partition: election candidate is not in ISR")

	// ErrUnsafeElection rejects a candidate whose log does not contain HW.
	ErrUnsafeElection = errors.New("partition: election candidate lacks committed prefix")

	// ErrReplicaCrashed indicates that a stopped replica cannot serve a request.
	ErrReplicaCrashed = errors.New("partition: replica is crashed")

	// ErrEpochNotFound indicates that the leader has no epoch mapping.
	ErrEpochNotFound = errors.New("partition: leader epoch not found")

	// ErrBadOffset indicates an invalid offset or offset gap.
	ErrBadOffset = errors.New("partition: invalid offset")

	// ErrTruncationUnsafe prevents truncating committed data.
	ErrTruncationUnsafe = errors.New("partition: truncation would remove committed records")
)
