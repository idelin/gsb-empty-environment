package rendezvous

import "time"

// CloseReason records why a round was atomically closed.
type CloseReason string

const (
	// CloseMaxNodes means the round reached the upper membership bound.
	CloseMaxNodes CloseReason = "max_nodes"
	// CloseJoinTimeout means the MinNodes quorum window elapsed.
	CloseJoinTimeout CloseReason = "join_timeout"
	// CloseForced means an explicit administrative closure was requested.
	CloseForced CloseReason = "forced"
)

// ChangeKind describes the membership transition that produced a round.
type ChangeKind string

const (
	ChangeInitial ChangeKind = "initial"
	ChangeJoin    ChangeKind = "join"
	ChangeLeave   ChangeKind = "leave"
	ChangeScale   ChangeKind = "scale"
	ChangeFailure ChangeKind = "failure"
)

// EventType enumerates coordinator lifecycle events.
type EventType string

const (
	EvRoundOpened       EventType = "round_opened"
	EvNodeJoined        EventType = "node_joined"
	EvRoundClosed       EventType = "round_closed"
	EvViewFenced        EventType = "view_fenced"
	EvNodeFailed        EventType = "node_failed"
	EvNodeLeft          EventType = "node_left"
	EvHeartbeatRejected EventType = "heartbeat_rejected"
	EvCommitRejected    EventType = "commit_rejected"
	EvGradientComplete  EventType = "gradient_step_complete"
	EvCheckpointValid   EventType = "checkpoint_step_valid"
	EvReshardPlanBuilt  EventType = "reshard_plan_built"
)

// NodeInfo is the immutable membership record of one node in a View.
type NodeInfo struct {
	NodeID    string
	SessionID string
	Rank      int
	JoinSeq   uint64
	JoinedAt  time.Time
	LastSeen  time.Time
}

// View is the consensus membership snapshot published when a round closes.
// Nodes is ordered by Rank, so Nodes[rank] is the member holding that rank.
type View struct {
	RoundID       uint64
	ParentRoundID uint64
	Change        ChangeKind
	Reason        CloseReason
	WorldSize     int
	MinNodes      int
	MaxNodes      int
	OpenedAt      time.Time
	ClosedAt      time.Time
	Nodes         []NodeInfo
}

// RankOf returns the dense rank assigned to nodeID.
func (v *View) RankOf(nodeID string) (int, bool) {
	for i := range v.Nodes {
		if v.Nodes[i].NodeID == nodeID {
			return v.Nodes[i].Rank, true
		}
	}
	return 0, false
}

// Node returns the member holding the given rank.
func (v *View) Node(rank int) (NodeInfo, bool) {
	if rank < 0 || rank >= len(v.Nodes) {
		return NodeInfo{}, false
	}
	return v.Nodes[rank], true
}

// Event is a point-in-time lifecycle notification.
type Event struct {
	Type    EventType
	Time    time.Time
	RoundID uint64
	NodeID  string
	Step    int64
	View    *View
	Detail  string
	Err     error
}

// UnitRange is a half-open range [Start, End) of logical parameter bytes.
type UnitRange struct {
	Start int64
	End   int64
}

// Len returns the range length.
func (r UnitRange) Len() int64 { return r.End - r.Start }

// CoordinatorStats is a point-in-time summary of coordinator state.
type CoordinatorStats struct {
	NextRoundID   uint64
	ClosedViews   int
	HasActiveView bool
	FormingRound  uint64
	EventCount    int
	LatestStep    int64
}
