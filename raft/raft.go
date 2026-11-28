// Package raft re-exports the module-root implementation. It exists so callers
// can import either prescreen.local/ps-7abef39662 or
// prescreen.local/ps-7abef39662/raft.
package raft

import core "prescreen.local/ps-7abef39662"

type (
	NodeID         = core.NodeID
	State          = core.State
	RaftState      = core.RaftState
	EntryType      = core.EntryType
	Entry          = core.Entry
	Snapshot       = core.Snapshot
	Configuration  = core.Configuration
	ConfChangeType = core.ConfChangeType
	ConfChange     = core.ConfChange
	MsgType        = core.MsgType
	Message        = core.Message
	HardState      = core.HardState
	SoftState      = core.SoftState
	ReadState      = core.ReadState
	Ready          = core.Ready
	Config         = core.Config
	Node           = core.Node
	Raft           = core.Raft
)

const (
	None = core.None

	StateFollower     = core.StateFollower
	StatePreCandidate = core.StatePreCandidate
	StateCandidate    = core.StateCandidate
	StateLeader       = core.StateLeader

	EntryNormal     = core.EntryNormal
	EntryConfChange = core.EntryConfChange
	EntryNoOp       = core.EntryNoOp

	ConfChangeAddNode        = core.ConfChangeAddNode
	ConfChangeRemoveNode     = core.ConfChangeRemoveNode
	ConfChangeAddLearnerNode = core.ConfChangeAddLearnerNode
	ConfChangePromoteLearner = core.ConfChangePromoteLearner
	ConfChangeAddLearner     = core.ConfChangeAddLearner
	ConfChangePromoteNode    = core.ConfChangePromoteNode

	MsgHup           = core.MsgHup
	MsgPreVote       = core.MsgPreVote
	MsgPreVoteResp   = core.MsgPreVoteResp
	MsgVote          = core.MsgVote
	MsgVoteResp      = core.MsgVoteResp
	MsgApp           = core.MsgApp
	MsgAppResp       = core.MsgAppResp
	MsgHeartbeat     = core.MsgHeartbeat
	MsgHeartbeatResp = core.MsgHeartbeatResp
	MsgSnap          = core.MsgSnap
	MsgSnapResp      = core.MsgSnapResp
	MsgReadIndex     = core.MsgReadIndex
	MsgReadIndexResp = core.MsgReadIndexResp
	MsgPropose       = core.MsgPropose
	MsgConfChange    = core.MsgConfChange

	MsgPreVoteReq          = core.MsgPreVoteReq
	MsgVoteReq             = core.MsgVoteReq
	MsgAppend              = core.MsgAppend
	MsgAppendResp          = core.MsgAppendResp
	MsgInstallSnapshot     = core.MsgInstallSnapshot
	MsgInstallSnapshotResp = core.MsgInstallSnapshotResp
	MsgReadIndexReq        = core.MsgReadIndexReq
)

var (
	ErrNotLeader              = core.ErrNotLeader
	ErrNoLeader               = core.ErrNoLeader
	ErrProposalDropped        = core.ErrProposalDropped
	ErrConfigChangeInProgress = core.ErrConfigChangeInProgress
	ErrInvalidConfigChange    = core.ErrInvalidConfigChange
	ErrCompacted              = core.ErrCompacted
	ErrUnavailable            = core.ErrUnavailable
	ErrSnapshotOutOfDate      = core.ErrSnapshotOutOfDate
	ErrStopped                = core.ErrStopped
)

var (
	NewNode             = core.NewNode
	NewRaft             = core.NewRaft
	New                 = core.New
	NewConfiguration    = core.NewConfiguration
	JointConfiguration  = core.JointConfiguration
	EncodeConfiguration = core.EncodeConfiguration
	DecodeConfiguration = core.DecodeConfiguration
	EncodeConfChange    = core.EncodeConfChange
)
