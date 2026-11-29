// Package kraft implements a deterministic, in-memory model of the KRaft
// quorum state machine introduced by KIP-853.
//
// The package is intentionally free of external dependencies. It models the
// safety-critical parts of dynamic controller membership: epoch-based voting,
// single-server voter changes, immediate VotersRecord activation, catch-up
// gating, leader self-removal, and snapshots carrying a committed voter set.
package kraft

import (
	"fmt"
	"strconv"
)

// NodeID is the stable identifier of a KRaft controller.
type NodeID uint64

// String returns the decimal representation of the node id.
func (id NodeID) String() string {
	return strconv.FormatUint(uint64(id), 10)
}

// Epoch is a KRaft election epoch. Epochs are monotonically increasing.
type Epoch uint64

// Offset is a zero-based log offset. The offset -1 denotes "before the first
// entry" and is used for an empty log and for the initial high watermark.
type Offset int64

const (
	// NoOffset is the offset immediately before the first log entry.
	NoOffset Offset = -1

	// DefaultCaughtUpThreshold is the default allowed replication lag, in log
	// entries, when AddVoter promotes an observer to a voter.
	DefaultCaughtUpThreshold Offset = 10
)

// Role is the replica's current quorum role.
type Role uint8

const (
	// RoleObserver is a replica that fetches the log but does not vote.
	RoleObserver Role = iota
	// RoleFollower is a voting replica that is not the leader.
	RoleFollower
	// RoleCandidate is a voting replica soliciting votes.
	RoleCandidate
	// RoleLeader is the active leader.
	RoleLeader
	// RoleResigned is a leader that committed its own removal and must not
	// append or commit further writes.
	RoleResigned
)

// String returns a human-readable role name.
func (role Role) String() string {
	switch role {
	case RoleObserver:
		return "observer"
	case RoleFollower:
		return "follower"
	case RoleCandidate:
		return "candidate"
	case RoleLeader:
		return "leader"
	case RoleResigned:
		return "resigned"
	default:
		return fmt.Sprintf("role(%d)", uint8(role))
	}
}

// EntryType identifies the payload carried by a log entry.
type EntryType uint8

const (
	// EntryCommand is an application or controller command.
	EntryCommand EntryType = iota
	// EntryVotersRecord replaces the active voter set immediately when it is
	// appended, even before the entry is committed.
	EntryVotersRecord
)

// String returns a human-readable entry type name.
func (entryType EntryType) String() string {
	switch entryType {
	case EntryCommand:
		return "command"
	case EntryVotersRecord:
		return "voters-record"
	default:
		return fmt.Sprintf("entry-type(%d)", uint8(entryType))
	}
}

// LogEntry is one record in the controller log.
type LogEntry struct {
	Offset Offset
	Epoch  Epoch
	Type   EntryType
	Voters VoterSet
	Data   []byte
}

// Clone returns a deep copy of the entry.
func (entry LogEntry) Clone() LogEntry {
	entry.Voters = entry.Voters.Clone()
	entry.Data = append([]byte(nil), entry.Data...)
	return entry
}

// Snapshot is a compacted view of the committed log prefix.
//
// Voters is the effective committed voter set at Offset. VotersOffset is the
// offset of the latest VotersRecord included in that voter set, or -1 when the
// voter set comes from the initial configuration.
type Snapshot struct {
	Offset       Offset
	Epoch        Epoch
	Voters       VoterSet
	VotersOffset Offset
	Data         []byte
}

// Clone returns a deep copy of the snapshot.
func (snapshot Snapshot) Clone() Snapshot {
	snapshot.Voters = snapshot.Voters.Clone()
	snapshot.Data = append([]byte(nil), snapshot.Data...)
	return snapshot
}

// Validate checks the structural invariants of a snapshot.
func (snapshot Snapshot) Validate() error {
	if snapshot.Offset < NoOffset {
		return newError(CodeInvalidSnapshot, "snapshot offset must be >= -1")
	}
	if snapshot.Voters.Empty() {
		return newError(CodeInvalidVoterSet, "snapshot voter set must not be empty")
	}
	if snapshot.VotersOffset < NoOffset || snapshot.VotersOffset > snapshot.Offset {
		return newError(CodeInvalidSnapshot, "snapshot voters offset must be between -1 and the snapshot offset")
	}
	return nil
}

// AppendEntriesRequest is a leader-to-follower log replication request.
type AppendEntriesRequest struct {
	Epoch         Epoch
	Leader        NodeID
	PrevLogOffset Offset
	PrevLogEpoch  Epoch
	Entries       []LogEntry
	LeaderCommit  Offset
}

// AppendEntriesResponse is a follower's response to log replication.
type AppendEntriesResponse struct {
	Epoch          Epoch
	Follower       NodeID
	Success        bool
	MatchOffset    Offset
	ConflictOffset Offset
	Code           ErrorCode
}

// VoteRequest is a KRaft epoch vote request.
type VoteRequest struct {
	Epoch         Epoch
	Candidate     NodeID
	LastLogOffset Offset
	LastLogEpoch  Epoch
}

// VoteResponse is a response to a KRaft epoch vote request.
type VoteResponse struct {
	Epoch   Epoch
	Voter   NodeID
	Granted bool
	Code    ErrorCode
}
