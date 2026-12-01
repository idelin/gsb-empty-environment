package rendezvous

import "errors"

// Sentinel errors returned by the coordinator. Callers should use errors.Is
// to detect fencing and checkpoint safety failures.
var (
	ErrInvalidConfig      = errors.New("rendezvous: invalid configuration")
	ErrInvalidRequest     = errors.New("rendezvous: invalid request")
	ErrCoordinatorClosed  = errors.New("rendezvous: coordinator closed")
	ErrStaleRound         = errors.New("rendezvous: stale rendezvous round (generation fenced)")
	ErrRoundNotActive     = errors.New("rendezvous: round is not the active governing view")
	ErrNodeNotMember      = errors.New("rendezvous: node is not a member of the round")
	ErrInvalidRank        = errors.New("rendezvous: invalid rank")
	ErrRankMismatch       = errors.New("rendezvous: rank is not owned by the requesting node")
	ErrStepNotRegistered  = errors.New("rendezvous: checkpoint step is not registered")
	ErrStepConflict       = errors.New("rendezvous: checkpoint step registered with a different world size")
	ErrCheckpointNotValid = errors.New("rendezvous: checkpoint step is not complete and verified")
	ErrShardMissing       = errors.New("rendezvous: checkpoint shard is missing from the store")
	ErrChecksumMismatch   = errors.New("rendezvous: checkpoint checksum mismatch")
	ErrReshardBounds      = errors.New("rendezvous: invalid reshard bounds")
)
