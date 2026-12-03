package epaxos

import "errors"

var (
	// ErrNoRecoveryQuorum means fewer than SlowQuorumSize Prepare replies.
	ErrNoRecoveryQuorum = errors.New("epaxos: explicit Prepare did not receive a slow quorum")

	// ErrConflictingRecoveryState means quorum replies disagree about a
	// decided/accepted instance in a way that cannot be safely merged.
	ErrConflictingRecoveryState = errors.New("epaxos: conflicting recovery state for same instance")

	// ErrMissingDependency means a planned dependency is not in the committed
	// record set; the executor should wait for it.
	ErrMissingDependency = errors.New("epaxos: committed dependency instance is missing")

	// ErrMissingCommand means an execution plan references no command.
	ErrMissingCommand = errors.New("epaxos: execution plan references a missing command")
)
