package epaxos

import (
	"fmt"
	"sort"
)

// CommitOutcome records the complete deterministic result of one Submit.
type CommitOutcome struct {
	Leader     NodeID
	Instance   InstanceID
	Fast       bool
	Quorum     int
	FastResult FastPathResult
	PreAccepts []PreAcceptResponse
	Merged     Attributes
	Ballot     Ballot
	Accept     *AcceptOutcome
	Commits    []CommitResponse
	Committed  bool
}

// AcceptOutcome summarizes a standard Accept phase.
type AcceptOutcome struct {
	Ballot    Ballot
	Responses []AcceptResponse
	Quorum    int
	Accepted  int
	Committed bool
}

// RecoveryOutcome records explicit Prepare adjudication and continuation.
type RecoveryOutcome struct {
	Taker     NodeID
	Ballot    Ballot
	Decision  RecoveryDecision
	Prepares  []PrepareResponse
	Accept    *AcceptOutcome
	Commits   []CommitResponse
	Committed bool
}

// Cluster is an in-process, deterministic EPaxos deployment.
//
// It is both a test harness and a reference wiring example: each Node remains
// a standalone protocol state machine, while Cluster performs synchronous
// fan-out and quorum orchestration.
type Cluster struct {
	ids      []NodeID
	nodes    map[NodeID]*Node
	detector ConflictDetector
}

// NewCluster creates a cluster with sorted node IDs and the given detector.
// A nil detector uses exact Key intersection.
func NewCluster(ids []NodeID, detector ConflictDetector) *Cluster {
	sortedIDs := append([]NodeID(nil), ids...)
	sort.Slice(sortedIDs, func(i, j int) bool { return sortedIDs[i] < sortedIDs[j] })
	if detector == nil {
		detector = KeySetConflictDetector{}
	}
	cluster := &Cluster{
		ids:      sortedIDs,
		nodes:    make(map[NodeID]*Node, len(sortedIDs)),
		detector: detector,
	}
	for _, id := range sortedIDs {
		cluster.nodes[id] = NewNode(NodeConfig{ID: id, N: len(sortedIDs), Detector: detector})
	}
	return cluster
}

// IDs returns a sorted copy of cluster node IDs.
func (c *Cluster) IDs() []NodeID {
	return append([]NodeID(nil), c.ids...)
}

// N returns the cluster size.
func (c *Cluster) N() int {
	return len(c.ids)
}

// Node returns a node and whether it exists.
func (c *Cluster) Node(id NodeID) (*Node, bool) {
	node, ok := c.nodes[id]
	return node, ok
}

// MustNode returns a node or panics for an unknown ID.
func (c *Cluster) MustNode(id NodeID) *Node {
	node, ok := c.nodes[id]
	if !ok {
		panic(fmt.Sprintf("epaxos: unknown node %q", id))
	}
	return node
}

// Detector returns the cluster conflict detector.
func (c *Cluster) Detector() ConflictDetector {
	return c.detector
}

// AttachKV installs an independent KVStore state machine on every node and
// returns the stores keyed by node ID.
func (c *Cluster) AttachKV() map[NodeID]*KVStore {
	stores := make(map[NodeID]*KVStore, len(c.ids))
	for _, id := range c.ids {
		store := NewKVStore()
		stores[id] = store
		c.MustNode(id).SetMachine(store)
	}
	return stores
}

// Submit runs the complete PreAccept -> Fast Commit or merged Slow Accept ->
// Commit flow using synchronous in-process delivery.
func (c *Cluster) Submit(leaderID NodeID, command *Command) (*CommitOutcome, error) {
	leader, ok := c.Node(leaderID)
	if !ok {
		return nil, fmt.Errorf("epaxos: unknown command leader %q", leaderID)
	}
	if command == nil {
		return nil, fmt.Errorf("epaxos: command is nil")
	}

	request := leader.BeginCommand(command)
	outcome := &CommitOutcome{
		Leader:   leaderID,
		Instance: request.Instance,
		Ballot:   Ballot{Term: 1, Leader: leaderID},
	}

	preAccepts := make([]PreAcceptResponse, 0, len(c.ids))
	for _, id := range c.ids {
		preAccepts = append(preAccepts, c.MustNode(id).HandlePreAccept(request))
	}
	outcome.PreAccepts = preAccepts

	quorum, err := FastQuorumSize(c.N())
	if err != nil {
		return outcome, err
	}
	quorumSet, err := FastQuorumSet(c.ids, leaderID)
	if err != nil {
		return outcome, err
	}
	voteByNode := make(map[NodeID]FastVote, len(preAccepts))
	for _, response := range preAccepts {
		voteByNode[response.From] = FastVote{
			Node:   response.From,
			OK:     response.OK,
			Attrs:  response.Attrs,
			Reason: response.Reason,
		}
	}
	selectedVotes := make([]FastVote, 0, quorum)
	for _, id := range quorumSet {
		selectedVotes = append(selectedVotes, voteByNode[id])
	}
	fastResult := CheckFastPath(quorum, selectedVotes)
	outcome.Quorum = quorum
	outcome.FastResult = fastResult

	if fastResult.Fast {
		outcome.Fast = true
		outcome.Merged = fastResult.Attributes
		outcome.Commits = c.CommitAll(leaderID, request.Instance, command, fastResult.Attributes, true, Ballot{})
		outcome.Committed = allCommitResponsesOK(outcome.Commits)
		return outcome, nil
	}

	mergeParts := []Attributes{request.Attrs}
	for _, response := range preAccepts {
		if response.OK {
			mergeParts = append(mergeParts, response.Attrs)
		}
	}
	merged := MergeAttributes(mergeParts...)
	outcome.Merged = merged

	accept := c.RunAccept(leaderID, request.Instance, command, merged, outcome.Ballot)
	outcome.Accept = accept
	if !accept.Committed {
		return outcome, nil
	}

	outcome.Commits = c.CommitAll(leaderID, request.Instance, command, merged, false, outcome.Ballot)
	outcome.Committed = allCommitResponsesOK(outcome.Commits)
	return outcome, nil
}

// RunAccept fans an Accept request out to all nodes and counts the slow
// majority quorum.
func (c *Cluster) RunAccept(from NodeID, instance InstanceID, command *Command, attrs Attributes, ballot Ballot) *AcceptOutcome {
	request := AcceptRequest{
		From:     from,
		Instance: instance,
		Ballot:   ballot,
		Command:  command,
		Attrs:    attrs,
	}
	responses := make([]AcceptResponse, 0, len(c.ids))
	accepted := 0
	for _, id := range c.ids {
		response := c.MustNode(id).HandleAccept(request)
		responses = append(responses, response)
		if response.OK {
			accepted++
		}
	}
	quorum := SlowQuorumSize(c.N())
	return &AcceptOutcome{
		Ballot:    ballot,
		Responses: responses,
		Quorum:    quorum,
		Accepted:  accepted,
		Committed: accepted >= quorum,
	}
}

// CommitAll broadcasts a commit certificate to every node.
func (c *Cluster) CommitAll(from NodeID, instance InstanceID, command *Command, attrs Attributes, fast bool, ballot Ballot) []CommitResponse {
	request := CommitRequest{
		From:     from,
		Instance: instance,
		Ballot:   ballot,
		Command:  command,
		Attrs:    attrs,
		Fast:     fast,
	}
	responses := make([]CommitResponse, 0, len(c.ids))
	for _, id := range c.ids {
		responses = append(responses, c.MustNode(id).HandleCommit(request))
	}
	return responses
}

// BroadcastPrepare sends an explicit Prepare to every node.
func (c *Cluster) BroadcastPrepare(request PrepareRequest) []PrepareResponse {
	responses := make([]PrepareResponse, 0, len(c.ids))
	for _, id := range c.ids {
		responses = append(responses, c.MustNode(id).HandlePrepare(request))
	}
	return responses
}

// RecoverInstance runs Explicit Prepare with the supplied ballot and continues
// the adjudicated path: Commit for Committed, or Accept for Accepted/merged
// PreAccepted.
func (c *Cluster) RecoverInstanceWithBallot(taker NodeID, instance InstanceID, ballot Ballot) (*RecoveryOutcome, error) {
	if _, ok := c.Node(taker); !ok {
		return nil, fmt.Errorf("epaxos: unknown recovery leader %q", taker)
	}
	prepares := c.BroadcastPrepare(PrepareRequest{From: taker, Ballot: ballot, Instance: instance})
	decision, err := AdjudicateRecovery(SlowQuorumSize(c.N()), prepares)
	outcome := &RecoveryOutcome{Taker: taker, Ballot: ballot, Decision: decision, Prepares: prepares}
	if err != nil {
		return outcome, err
	}

	switch decision.Kind {
	case RecoveryCommitted:
		outcome.Commits = c.CommitAll(taker, instance, decision.Command, decision.Attrs, decision.Fast, Ballot{})
		outcome.Committed = allCommitResponsesOK(outcome.Commits)
	case RecoveryAccepted, RecoveryPreAccepted:
		accept := c.RunAccept(taker, instance, decision.Command, decision.Attrs, ballot)
		outcome.Accept = accept
		if accept.Committed {
			outcome.Commits = c.CommitAll(taker, instance, decision.Command, decision.Attrs, false, ballot)
			outcome.Committed = allCommitResponsesOK(outcome.Commits)
		}
	case RecoveryEmpty, RecoveryNoQuorum:
		// No continuation is safe or possible in this synchronous helper.
	}
	return outcome, nil
}

// RecoverInstance uses the conventional first recovery ballot term 2.
func (c *Cluster) RecoverInstance(taker NodeID, instance InstanceID) (*RecoveryOutcome, error) {
	return c.RecoverInstanceWithBallot(taker, instance, Ballot{Term: 2, Leader: taker})
}

// ExecuteAll plans and executes all committed records on every node.
func (c *Cluster) ExecuteAll() (map[NodeID]*ExecutionPlan, error) {
	plans := make(map[NodeID]*ExecutionPlan, len(c.ids))
	for _, id := range c.ids {
		plan, err := c.MustNode(id).ExecuteCommitted()
		if err != nil {
			return plans, fmt.Errorf("epaxos: execute %s: %w", id, err)
		}
		plans[id] = plan
	}
	return plans, nil
}

func allCommitResponsesOK(responses []CommitResponse) bool {
	for _, response := range responses {
		if !response.OK {
			return false
		}
	}
	return true
}
