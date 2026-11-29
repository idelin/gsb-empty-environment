package kraft

import (
	"errors"
	"fmt"
)

// ErrorCode is a stable machine-readable failure code.
type ErrorCode string

const (
	CodeNotLeader         ErrorCode = "NOT_LEADER"
	CodeResigned          ErrorCode = "RESIGNED"
	CodeResigning         ErrorCode = "RESIGNING"
	CodeStaleEpoch        ErrorCode = "STALE_EPOCH"
	CodeUnstableVoterSet  ErrorCode = "UNSTABLE_VOTER_SET"
	CodeVoterNotCaughtUp  ErrorCode = "VOTER_NOT_CAUGHT_UP"
	CodeVoterAlreadyVoter ErrorCode = "VOTER_ALREADY_EXISTS"
	CodeUnknownVoter      ErrorCode = "UNKNOWN_VOTER"
	CodeVoterNotEligible  ErrorCode = "VOTER_NOT_ELIGIBLE"
	CodeInvalidVoterSet   ErrorCode = "INVALID_VOTER_SET"
	CodeInvalidSnapshot   ErrorCode = "INVALID_SNAPSHOT"
	CodeStaleSnapshot     ErrorCode = "STALE_SNAPSHOT"
	CodeSnapshotMismatch  ErrorCode = "SNAPSHOT_MISMATCH"
	CodeMissingPrev       ErrorCode = "MISSING_PREV_ENTRY"
	CodeLogMismatch       ErrorCode = "LOG_EPOCH_MISMATCH"
	CodeInvalidAppend     ErrorCode = "INVALID_APPEND"
	CodeConflictingLeader ErrorCode = "CONFLICTING_LEADER"
	CodeLeaderNotEligible ErrorCode = "LEADER_NOT_ELIGIBLE"
	CodeAlreadyVoted      ErrorCode = "ALREADY_VOTED"
	CodeLogOutOfDate      ErrorCode = "LOG_OUT_OF_DATE"
	CodeElectionLost      ErrorCode = "ELECTION_LOST"
	CodeNeedSnapshot      ErrorCode = "NEED_SNAPSHOT"
	CodeNotConverged      ErrorCode = "NOT_CONVERGED"
	CodeInvalidArgument   ErrorCode = "INVALID_ARGUMENT"
	CodeUnknownNode       ErrorCode = "UNKNOWN_NODE"
)

var (
	// ErrNotLeader is returned when a leader-only operation reaches a replica
	// that is not the active leader.
	ErrNotLeader = errors.New("kraft: replica is not the leader")
	// ErrResigned is returned after a leader has committed its own removal.
	ErrResigned = errors.New("kraft: leader has resigned")
	// ErrResigning is returned while a self-removing leader waits for the
	// removal record to commit.
	ErrResigning = errors.New("kraft: leader is resigning")
	// ErrStaleEpoch is returned for requests or responses from an older epoch.
	ErrStaleEpoch = errors.New("kraft: stale epoch")
	// ErrUnstableVoterSet is returned when a new membership change is attempted
	// while a previously appended VotersRecord is still uncommitted.
	ErrUnstableVoterSet = errors.New("kraft: unstable voter set")
	// ErrVoterNotCaughtUp is returned when an observer is too far behind to be
	// admitted to the voter set.
	ErrVoterNotCaughtUp = errors.New("kraft: voter is not caught up")
	// ErrVoterAlreadyExists is returned when AddVoter targets a current voter.
	ErrVoterAlreadyExists = errors.New("kraft: voter already exists")
	// ErrUnknownVoter is returned when RemoveVoter targets a non-voter.
	ErrUnknownVoter = errors.New("kraft: unknown voter")
	// ErrVoterNotEligible is returned when a node is not in the active voter set.
	ErrVoterNotEligible = errors.New("kraft: voter is not eligible")
	// ErrInvalidVoterSet is returned for an empty or otherwise invalid set.
	ErrInvalidVoterSet = errors.New("kraft: invalid voter set")
	// ErrInvalidSnapshot is returned for a structurally invalid snapshot.
	ErrInvalidSnapshot = errors.New("kraft: invalid snapshot")
	// ErrStaleSnapshot is returned when an older snapshot would replace newer
	// local state.
	ErrStaleSnapshot = errors.New("kraft: stale snapshot")
	// ErrSnapshotMismatch is returned when a snapshot conflicts with committed
	// local log state.
	ErrSnapshotMismatch = errors.New("kraft: snapshot conflicts with local log")
	// ErrMissingPrev is returned when a follower does not have the entry named
	// by PrevLogOffset.
	ErrMissingPrev = errors.New("kraft: missing previous log entry")
	// ErrLogMismatch is returned when a follower's PrevLogEpoch does not match.
	ErrLogMismatch = errors.New("kraft: log epoch mismatch")
	// ErrInvalidAppend is returned for a malformed append request.
	ErrInvalidAppend = errors.New("kraft: invalid append request")
	// ErrConflictingLeader is returned when two leaders claim the same epoch.
	ErrConflictingLeader = errors.New("kraft: conflicting leader in the same epoch")
	// ErrLeaderNotEligible is returned when a request names a leader outside the
	// active voter set.
	ErrLeaderNotEligible = errors.New("kraft: leader is not an active voter")
	// ErrAlreadyVoted is returned when the replica has voted for another
	// candidate in the same epoch.
	ErrAlreadyVoted = errors.New("kraft: already voted in this epoch")
	// ErrLogOutOfDate is returned when a candidate's log is less complete than
	// the local log.
	ErrLogOutOfDate = errors.New("kraft: candidate log is out of date")
	// ErrElectionLost is returned when an election cannot obtain a majority.
	ErrElectionLost = errors.New("kraft: election did not obtain a majority")
	// ErrNeedSnapshot is returned when the requested log offset has already
	// been compacted and must be recovered from a snapshot.
	ErrNeedSnapshot = errors.New("kraft: snapshot required")
	// ErrNotConverged is returned when the deterministic simulator cannot reach
	// a stable state within its replication round limit.
	ErrNotConverged = errors.New("kraft: simulation did not converge")
	// ErrInvalidArgument is returned for malformed public API input.
	ErrInvalidArgument = errors.New("kraft: invalid argument")
	// ErrUnknownNode is returned when a simulator references a missing node.
	ErrUnknownNode = errors.New("kraft: unknown node")
)

// Error carries a stable ErrorCode and an optional cause. It supports
// errors.Is against both the cause and the corresponding sentinel.
type Error struct {
	Code    ErrorCode
	Message string
	cause   error
}

// Error implements the error interface.
func (err *Error) Error() string {
	if err.Message == "" {
		return fmt.Sprintf("kraft: %s", err.Code)
	}
	return fmt.Sprintf("kraft: %s: %s", err.Code, err.Message)
}

// Unwrap exposes the sentinel error used for errors.Is checks.
func (err *Error) Unwrap() error {
	return err.cause
}

func newError(code ErrorCode, message string) *Error {
	return &Error{
		Code:    code,
		Message: message,
		cause:   sentinelForCode(code),
	}
}

func sentinelForCode(code ErrorCode) error {
	switch code {
	case CodeNotLeader:
		return ErrNotLeader
	case CodeResigned:
		return ErrResigned
	case CodeResigning:
		return ErrResigning
	case CodeStaleEpoch:
		return ErrStaleEpoch
	case CodeUnstableVoterSet:
		return ErrUnstableVoterSet
	case CodeVoterNotCaughtUp:
		return ErrVoterNotCaughtUp
	case CodeVoterAlreadyVoter:
		return ErrVoterAlreadyExists
	case CodeUnknownVoter:
		return ErrUnknownVoter
	case CodeVoterNotEligible:
		return ErrVoterNotEligible
	case CodeInvalidVoterSet:
		return ErrInvalidVoterSet
	case CodeInvalidSnapshot:
		return ErrInvalidSnapshot
	case CodeStaleSnapshot:
		return ErrStaleSnapshot
	case CodeSnapshotMismatch:
		return ErrSnapshotMismatch
	case CodeMissingPrev:
		return ErrMissingPrev
	case CodeLogMismatch:
		return ErrLogMismatch
	case CodeInvalidAppend:
		return ErrInvalidAppend
	case CodeConflictingLeader:
		return ErrConflictingLeader
	case CodeLeaderNotEligible:
		return ErrLeaderNotEligible
	case CodeAlreadyVoted:
		return ErrAlreadyVoted
	case CodeLogOutOfDate:
		return ErrLogOutOfDate
	case CodeElectionLost:
		return ErrElectionLost
	case CodeNeedSnapshot:
		return ErrNeedSnapshot
	case CodeNotConverged:
		return ErrNotConverged
	case CodeInvalidArgument:
		return ErrInvalidArgument
	case CodeUnknownNode:
		return ErrUnknownNode
	default:
		return nil
	}
}

// ErrorCodeOf extracts the stable code from err. It returns an empty code for
// errors that do not originate in this package.
func ErrorCodeOf(err error) ErrorCode {
	var coded *Error
	if errors.As(err, &coded) {
		return coded.Code
	}
	return ""
}
