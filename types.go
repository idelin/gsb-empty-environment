package raft

import (
	"encoding/json"
	"errors"
	"fmt"
	"sort"
)

// NodeID identifies a member of a Raft group. Zero is reserved for "none".
type NodeID uint64

// None is the zero NodeID. It is used for "no leader" and "no vote".
const None NodeID = 0

// State is the role a node currently plays.
type State uint8

const (
	// StateFollower passively replicates the leader's log.
	StateFollower State = iota
	// StatePreCandidate solicits non-binding PreVote RPCs before increasing
	// its term.
	StatePreCandidate
	// StateCandidate solicits real votes for term+1.
	StateCandidate
	// StateLeader replicates entries and serves linearizable reads.
	StateLeader
)

func (s State) String() string {
	switch s {
	case StateFollower:
		return "follower"
	case StatePreCandidate:
		return "pre-candidate"
	case StateCandidate:
		return "candidate"
	case StateLeader:
		return "leader"
	default:
		return fmt.Sprintf("state(%d)", uint8(s))
	}
}

// RaftState is an alias kept for callers that prefer the more explicit name.
type RaftState = State

// EntryType classifies a log entry.
type EntryType uint8

const (
	// EntryNormal is an application command.
	EntryNormal EntryType = iota
	// EntryConfChange carries a serialized Configuration.
	EntryConfChange
	// EntryNoOp is appended by a newly elected leader. Committing an entry
	// from the leader's own term is what makes prior-term entries committed.
	EntryNoOp
)

func (t EntryType) String() string {
	switch t {
	case EntryNormal:
		return "normal"
	case EntryConfChange:
		return "conf-change"
	case EntryNoOp:
		return "no-op"
	default:
		return fmt.Sprintf("entry-type(%d)", uint8(t))
	}
}

// Entry is one replicated log record.
type Entry struct {
	Term  uint64
	Index uint64
	Type  EntryType
	Data  []byte
}

// Snapshot is a compacted prefix of the log, including the configuration
// that was effective at Index.
type Snapshot struct {
	Index uint64
	Term  uint64
	Conf  Configuration
	Data  []byte
}

// Clone returns a deep copy of the snapshot.
func (s Snapshot) Clone() Snapshot {
	out := s
	out.Conf = s.Conf.Clone()
	out.Data = append([]byte(nil), s.Data...)
	return out
}

// Configuration is a Raft membership configuration.
//
// A simple configuration uses OldVoters only. A joint configuration
// (C_old,new) has both OldVoters and NewVoters populated: every election,
// quorum check, and commit decision must satisfy a majority of both sets.
//
// Learners never vote and are never counted in a quorum.
type Configuration struct {
	OldVoters []NodeID
	NewVoters []NodeID
	Learners  []NodeID
}

// NewConfiguration creates a simple configuration from voters and learners.
func NewConfiguration(voters, learners []NodeID) Configuration {
	return Configuration{
		OldVoters: normalizeIDs(voters),
		Learners:  normalizeIDs(learners),
	}.normalized()
}

// JointConfiguration creates C_old,new.
func JointConfiguration(oldVoters, newVoters, learners []NodeID) Configuration {
	return Configuration{
		OldVoters: normalizeIDs(oldVoters),
		NewVoters: normalizeIDs(newVoters),
		Learners:  normalizeIDs(learners),
	}.normalized()
}

// IsJoint reports whether this is a joint configuration.
func (c Configuration) IsJoint() bool { return len(c.NewVoters) > 0 }

// Voters returns the voter set used for simple configurations. For a joint
// configuration it returns the union, which is useful for sending RPCs.
func (c Configuration) Voters() []NodeID {
	if !c.IsJoint() {
		return append([]NodeID(nil), c.OldVoters...)
	}
	return c.VoterUnion()
}

// VoterUnion returns the union of old and new voters in deterministic order.
func (c Configuration) VoterUnion() []NodeID {
	if !c.IsJoint() {
		return append([]NodeID(nil), c.OldVoters...)
	}
	seen := make(map[NodeID]struct{}, len(c.OldVoters)+len(c.NewVoters))
	out := make([]NodeID, 0, len(c.OldVoters)+len(c.NewVoters))
	for _, id := range c.OldVoters {
		if _, ok := seen[id]; !ok {
			seen[id] = struct{}{}
			out = append(out, id)
		}
	}
	for _, id := range c.NewVoters {
		if _, ok := seen[id]; !ok {
			seen[id] = struct{}{}
			out = append(out, id)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// IsVoter reports whether id votes in either side of the configuration.
func (c Configuration) IsVoter(id NodeID) bool {
	for _, v := range c.OldVoters {
		if v == id {
			return true
		}
	}
	for _, v := range c.NewVoters {
		if v == id {
			return true
		}
	}
	return false
}

// IsLearner reports whether id is a non-voting learner.
func (c Configuration) IsLearner(id NodeID) bool {
	if c.IsVoter(id) {
		return false
	}
	for _, v := range c.Learners {
		if v == id {
			return true
		}
	}
	return false
}

// ReplicationSet is the set of nodes that should receive log replication.
func (c Configuration) ReplicationSet() []NodeID {
	union := c.VoterUnion()
	seen := make(map[NodeID]struct{}, len(union)+len(c.Learners))
	out := make([]NodeID, 0, len(union)+len(c.Learners))
	for _, id := range union {
		seen[id] = struct{}{}
		out = append(out, id)
	}
	for _, id := range c.Learners {
		if _, ok := seen[id]; !ok {
			seen[id] = struct{}{}
			out = append(out, id)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// Quorum reports whether granted contains a majority of every voter set.
func (c Configuration) Quorum(granted map[NodeID]bool) bool {
	if !c.IsJoint() {
		return hasMajority(c.OldVoters, func(id NodeID) bool { return granted[id] })
	}
	return hasMajority(c.OldVoters, func(id NodeID) bool { return granted[id] }) &&
		hasMajority(c.NewVoters, func(id NodeID) bool { return granted[id] })
}

// QuorumIndex returns the largest index replicated on a majority of every
// voter set. For joint configurations this is the minimum of the two
// independently computed quorum indexes.
func (c Configuration) QuorumIndex(match map[NodeID]uint64) uint64 {
	if !c.IsJoint() {
		return setQuorumIndex(c.OldVoters, match)
	}
	oldIdx := setQuorumIndex(c.OldVoters, match)
	newIdx := setQuorumIndex(c.NewVoters, match)
	if newIdx < oldIdx {
		return newIdx
	}
	return oldIdx
}

// ToNew removes the old half of a joint configuration. It is the C_new
// configuration appended after C_old,new commits.
func (c Configuration) ToNew() Configuration {
	if !c.IsJoint() {
		return c.Clone()
	}
	return Configuration{
		OldVoters: append([]NodeID(nil), c.NewVoters...),
		Learners:  append([]NodeID(nil), c.Learners...),
	}.normalized()
}

// Clone returns a deep copy.
func (c Configuration) Clone() Configuration {
	return Configuration{
		OldVoters: append([]NodeID(nil), c.OldVoters...),
		NewVoters: append([]NodeID(nil), c.NewVoters...),
		Learners:  append([]NodeID(nil), c.Learners...),
	}
}

// Equal compares two configurations as sets.
func (c Configuration) Equal(other Configuration) bool {
	return sameIDs(c.OldVoters, other.OldVoters) &&
		sameIDs(c.NewVoters, other.NewVoters) &&
		sameIDs(c.Learners, other.Learners)
}

func (c Configuration) normalized() Configuration {
	out := Configuration{
		OldVoters: normalizeIDs(c.OldVoters),
		NewVoters: normalizeIDs(c.NewVoters),
		Learners:  normalizeIDs(c.Learners),
	}
	// A node is never both a voter and a learner.
	out.Learners = removeIDs(out.Learners, func(id NodeID) bool {
		return containsID(out.OldVoters, id) || containsID(out.NewVoters, id)
	})
	return out
}

// EncodeConfiguration serializes a configuration. The encoding is stable JSON
// so that configuration entries remain inspectable and dependency-free.
func EncodeConfiguration(c Configuration) []byte {
	b, err := json.Marshal(c.normalized())
	if err != nil {
		// Configuration only contains slices of integers, so this cannot fail.
		panic(err)
	}
	return b
}

// DecodeConfiguration deserializes a configuration entry payload.
func DecodeConfiguration(data []byte) (Configuration, error) {
	var c Configuration
	if err := json.Unmarshal(data, &c); err != nil {
		return Configuration{}, err
	}
	return c.normalized(), nil
}

func normalizeIDs(ids []NodeID) []NodeID {
	if len(ids) == 0 {
		return nil
	}
	seen := make(map[NodeID]struct{}, len(ids))
	out := make([]NodeID, 0, len(ids))
	for _, id := range ids {
		if id == None {
			continue
		}
		if _, ok := seen[id]; ok {
			continue
		}
		seen[id] = struct{}{}
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

func containsID(ids []NodeID, id NodeID) bool {
	for _, v := range ids {
		if v == id {
			return true
		}
	}
	return false
}

func removeIDs(ids []NodeID, remove func(NodeID) bool) []NodeID {
	out := ids[:0]
	for _, id := range ids {
		if !remove(id) {
			out = append(out, id)
		}
	}
	return out
}

func sameIDs(a, b []NodeID) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func hasMajority(ids []NodeID, ok func(NodeID) bool) bool {
	if len(ids) == 0 {
		return true
	}
	n := 0
	for _, id := range ids {
		if ok(id) {
			n++
		}
	}
	return n >= len(ids)/2+1
}

func setQuorumIndex(ids []NodeID, match map[NodeID]uint64) uint64 {
	if len(ids) == 0 {
		return 0
	}
	values := make([]uint64, 0, len(ids))
	for _, id := range ids {
		values = append(values, match[id])
	}
	sort.Slice(values, func(i, j int) bool { return values[i] < values[j] })
	// The majority index is the (len-majority+1)-th smallest value.
	majority := len(values)/2 + 1
	return values[len(values)-majority]
}

// ConfChangeType enumerates supported membership operations.
type ConfChangeType uint8

const (
	ConfChangeAddNode ConfChangeType = iota
	ConfChangeRemoveNode
	ConfChangeAddLearnerNode
	ConfChangePromoteLearner
)

// Aliases used by some Raft implementations.
const (
	ConfChangeAddLearner  = ConfChangeAddLearnerNode
	ConfChangePromoteNode = ConfChangePromoteLearner
)

func (t ConfChangeType) String() string {
	switch t {
	case ConfChangeAddNode:
		return "add-node"
	case ConfChangeRemoveNode:
		return "remove-node"
	case ConfChangeAddLearnerNode:
		return "add-learner"
	case ConfChangePromoteLearner:
		return "promote-learner"
	default:
		return fmt.Sprintf("conf-change(%d)", uint8(t))
	}
}

// ConfChange is a membership change request.
type ConfChange struct {
	Type    ConfChangeType
	NodeID  NodeID
	Context []byte
}

// MsgType identifies a Raft message.
type MsgType uint8

const (
	MsgHup MsgType = iota
	MsgPreVote
	MsgPreVoteResp
	MsgVote
	MsgVoteResp
	MsgApp
	MsgAppResp
	MsgHeartbeat
	MsgHeartbeatResp
	MsgSnap
	MsgSnapResp
	MsgReadIndex
	MsgReadIndexResp
	MsgPropose
	MsgConfChange
)

// Common alternative spellings.
const (
	MsgPreVoteReq          = MsgPreVote
	MsgVoteReq             = MsgVote
	MsgAppend              = MsgApp
	MsgAppendResp          = MsgAppResp
	MsgInstallSnapshot     = MsgSnap
	MsgInstallSnapshotResp = MsgSnapResp
	MsgReadIndexReq        = MsgReadIndex
)

func (t MsgType) String() string {
	switch t {
	case MsgHup:
		return "hup"
	case MsgPreVote:
		return "pre-vote"
	case MsgPreVoteResp:
		return "pre-vote-resp"
	case MsgVote:
		return "vote"
	case MsgVoteResp:
		return "vote-resp"
	case MsgApp:
		return "append"
	case MsgAppResp:
		return "append-resp"
	case MsgHeartbeat:
		return "heartbeat"
	case MsgHeartbeatResp:
		return "heartbeat-resp"
	case MsgSnap:
		return "snapshot"
	case MsgSnapResp:
		return "snapshot-resp"
	case MsgReadIndex:
		return "read-index"
	case MsgReadIndexResp:
		return "read-index-resp"
	case MsgPropose:
		return "propose"
	case MsgConfChange:
		return "conf-change"
	default:
		return fmt.Sprintf("msg(%d)", uint8(t))
	}
}

// Message is a transport-independent Raft RPC. The package never opens a
// socket: callers move these values between Nodes (or through a simulator).
type Message struct {
	Type MsgType
	From NodeID
	To   NodeID
	Term uint64

	// Log matching fields.
	LogTerm uint64
	Index   uint64
	Entries []Entry
	Commit  uint64

	Reject     bool
	RejectHint uint64
	Context    []byte
	Snapshot   *Snapshot
}

// HardState is the durable part of a Raft node.
type HardState struct {
	Term   uint64
	Vote   NodeID
	Commit uint64
}

// SoftState changes that are observable by the application.
type SoftState struct {
	Lead NodeID
	// State and RaftState are kept in sync; RaftState is an alias-friendly
	// spelling used by some callers.
	State     State
	RaftState State
}

// ReadState is released after a ReadIndex request has been confirmed by a
// quorum and its index has been applied to the state machine.
type ReadState struct {
	Index      uint64
	RequestCtx []byte
	// Context mirrors RequestCtx for callers using the shorter field name.
	Context []byte
}

// Ready is the output of a node for one drive loop iteration. The caller is
// expected to persist Entries/HardState, send Messages, apply
// CommittedEntries/Snapshot, then call Advance.
type Ready struct {
	Messages         []Message
	Entries          []Entry
	CommittedEntries []Entry
	Snapshot         *Snapshot
	HardState        HardState
	SoftState        *SoftState
	ReadStates       []ReadState
	MustSync         bool
}

var (
	// ErrNotLeader is returned when a proposal is submitted to a follower.
	ErrNotLeader = errors.New("raft: not leader")
	// ErrNoLeader is returned when a follower does not know a leader.
	ErrNoLeader = errors.New("raft: no leader")
	// ErrProposalDropped means the proposal was rejected locally.
	ErrProposalDropped = errors.New("raft: proposal dropped")
	// ErrConfigChangeInProgress protects the single in-flight membership
	// change invariant.
	ErrConfigChangeInProgress = errors.New("raft: configuration change already in progress")
	// ErrInvalidConfigChange means the requested transition is not legal.
	ErrInvalidConfigChange = errors.New("raft: invalid configuration change")
	// ErrCompacted means the requested log position is inside a snapshot.
	ErrCompacted = errors.New("raft: log entry compacted")
	// ErrUnavailable means the requested log position does not exist.
	ErrUnavailable = errors.New("raft: log entry unavailable")
	// ErrSnapshotOutOfDate is returned when an installed snapshot is older
	// than the local committed state.
	ErrSnapshotOutOfDate = errors.New("raft: snapshot is out of date")
	// ErrStopped is returned after a node is stopped.
	ErrStopped = errors.New("raft: node stopped")
)
