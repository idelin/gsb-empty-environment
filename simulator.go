package kraft

import (
	"fmt"
	"sort"
	"sync"
)

// Simulator is a deterministic in-memory controller cluster. All message
// exchange is explicit and single-threaded under the simulator lock; map
// iteration is replaced by sorted node ids so runs are repeatable.
type Simulator struct {
	mu sync.Mutex

	nodes      map[NodeID]*Replica
	reachable  map[NodeID]bool
	options    []Option
	epoch      Epoch
	maxEntries int
}

// NewSimulator creates one Replica for every voter in voters.
func NewSimulator(voters VoterSet, options ...Option) *Simulator {
	simulator := &Simulator{
		nodes:      make(map[NodeID]*Replica),
		reachable:  make(map[NodeID]bool),
		options:    append([]Option(nil), options...),
		maxEntries: 64,
	}
	for _, id := range voters.IDs() {
		simulator.nodes[id] = NewReplica(id, voters, options...)
		simulator.reachable[id] = true
	}
	return simulator
}

// NewSimulatorFromIDs creates a simulator from a list of voter ids.
func NewSimulatorFromIDs(ids ...NodeID) *Simulator {
	return NewSimulator(NewVoterSet(ids...))
}

// Node returns a replica by id.
func (simulator *Simulator) Node(id NodeID) (*Replica, bool) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	node, exists := simulator.nodes[id]
	return node, exists
}

// Nodes returns all replicas ordered by node id.
func (simulator *Simulator) Nodes() []*Replica {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	ids := simulator.sortedNodeIDsLocked()
	nodes := make([]*Replica, 0, len(ids))
	for _, id := range ids {
		nodes = append(nodes, simulator.nodes[id])
	}
	return nodes
}

// Leader returns the unique active leader, if there is one.
func (simulator *Simulator) Leader() (NodeID, bool) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	return simulator.leaderLocked()
}

// SetReachable controls whether messages to id are delivered.
func (simulator *Simulator) SetReachable(id NodeID, reachable bool) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	simulator.reachable[id] = reachable
}

// Reachable reports whether messages to id are delivered.
func (simulator *Simulator) Reachable(id NodeID) bool {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	return simulator.reachable[id]
}

// Elect runs a deterministic election for candidateID in a new epoch.
func (simulator *Simulator) Elect(candidateID NodeID) (Epoch, error) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()

	candidate, exists := simulator.nodes[candidateID]
	if !exists {
		return 0, newError(CodeUnknownNode, fmt.Sprintf("node %s does not exist", candidateID))
	}
	if !simulator.reachable[candidateID] {
		return 0, newError(CodeElectionLost, "candidate is unreachable")
	}

	epoch := simulator.nextEpochLocked()
	if err := candidate.StartElection(epoch); err != nil {
		return 0, err
	}
	if candidate.Role() != RoleLeader {
		request, err := candidate.ElectionRequest()
		if err != nil {
			return 0, err
		}
		for _, voterID := range candidate.ActiveVoters().IDs() {
			if voterID == candidateID || !simulator.reachable[voterID] {
				continue
			}
			voter, exists := simulator.nodes[voterID]
			if !exists {
				continue
			}
			response := voter.HandleVote(request)
			won, recordErr := candidate.RecordVote(response)
			if recordErr != nil {
				return 0, recordErr
			}
			if won {
				break
			}
		}
	}
	if candidate.Role() != RoleLeader {
		return 0, newError(CodeElectionLost, fmt.Sprintf("node %s failed to win epoch %d", candidateID, epoch))
	}
	simulator.epoch = epoch
	if err := simulator.syncUntilStableLocked(); err != nil {
		return 0, err
	}
	return epoch, nil
}

// AddObserver creates a non-voting replica and synchronizes it from the
// current leader.
func (simulator *Simulator) AddObserver(id NodeID) error {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	_, err := simulator.addObserverLocked(id)
	return err
}

// AddVoter promotes an observer through the leader's catch-up gate.
func (simulator *Simulator) AddVoter(id NodeID) (Offset, error) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()

	leaderID, exists := simulator.leaderLocked()
	if !exists {
		return NoOffset, newError(CodeNotLeader, "cluster has no leader")
	}
	leader := simulator.nodes[leaderID]
	if _, exists := simulator.nodes[id]; !exists {
		if _, err := simulator.addObserverLocked(id); err != nil {
			return NoOffset, err
		}
	}
	offset, err := leader.AddVoter(id)
	if err != nil {
		return NoOffset, err
	}
	if err := simulator.syncUntilStableLocked(); err != nil {
		return NoOffset, err
	}
	return offset, nil
}

// RemoveVoter removes a voter. If the leader removes itself, the simulator
// continues replication until the removal commits and the leader resigns.
func (simulator *Simulator) RemoveVoter(id NodeID) (Offset, error) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()

	leaderID, exists := simulator.leaderLocked()
	if !exists {
		return NoOffset, newError(CodeNotLeader, "cluster has no leader")
	}
	leader := simulator.nodes[leaderID]
	offset, err := leader.RemoveVoter(id)
	if err != nil {
		return NoOffset, err
	}
	if err := simulator.syncUntilStableLocked(); err != nil {
		return NoOffset, err
	}
	return offset, nil
}

// Append appends a command through the current leader and replicates it.
func (simulator *Simulator) Append(data []byte) (Offset, error) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()

	leaderID, exists := simulator.leaderLocked()
	if !exists {
		return NoOffset, newError(CodeNotLeader, "cluster has no leader")
	}
	offset, err := simulator.nodes[leaderID].Append(data)
	if err != nil {
		return NoOffset, err
	}
	if err := simulator.syncUntilStableLocked(); err != nil {
		return NoOffset, err
	}
	return offset, nil
}

// Settle performs replication rounds until no replica advances or the leader
// resigns.
func (simulator *Simulator) Settle() error {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	return simulator.syncUntilStableLocked()
}

// Step performs one replication round. It reports whether any state advanced.
func (simulator *Simulator) Step() (bool, error) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	return simulator.syncRoundLocked()
}

// InstallLeaderSnapshot creates a snapshot on the current leader and installs
// it into targetID, then catches the target up from the remaining log.
func (simulator *Simulator) InstallLeaderSnapshot(targetID NodeID) (Snapshot, error) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()

	leaderID, exists := simulator.leaderLocked()
	if !exists {
		return Snapshot{}, newError(CodeNotLeader, "cluster has no leader")
	}
	target, exists := simulator.nodes[targetID]
	if !exists {
		return Snapshot{}, newError(CodeUnknownNode, fmt.Sprintf("node %s does not exist", targetID))
	}
	if targetID == leaderID {
		return Snapshot{}, newError(CodeInvalidArgument, "leader cannot install a snapshot into itself")
	}
	snapshot, err := simulator.nodes[leaderID].CreateSnapshot(nil)
	if err != nil {
		return Snapshot{}, err
	}
	if err := target.InstallSnapshot(snapshot); err != nil {
		return Snapshot{}, err
	}
	_ = simulator.nodes[leaderID].SetNextOffsetFor(targetID, target.LogEnd()+1)
	if err := simulator.syncUntilStableLocked(); err != nil {
		return Snapshot{}, err
	}
	return snapshot, nil
}

// InstallSnapshotFrom installs a caller-provided snapshot into targetID.
func (simulator *Simulator) InstallSnapshotFrom(targetID NodeID, snapshot Snapshot) error {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()

	target, exists := simulator.nodes[targetID]
	if !exists {
		return newError(CodeUnknownNode, fmt.Sprintf("node %s does not exist", targetID))
	}
	if err := target.InstallSnapshot(snapshot); err != nil {
		return err
	}
	if leaderID, leaderExists := simulator.leaderLocked(); leaderExists {
		_ = simulator.nodes[leaderID].SetNextOffsetFor(targetID, target.LogEnd()+1)
	}
	return simulator.syncUntilStableLocked()
}

// Snapshot returns a snapshot from id through its current high watermark.
func (simulator *Simulator) Snapshot(id NodeID) (Snapshot, error) {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	node, exists := simulator.nodes[id]
	if !exists {
		return Snapshot{}, newError(CodeUnknownNode, fmt.Sprintf("node %s does not exist", id))
	}
	return node.CreateSnapshot(nil)
}

// Epoch returns the highest epoch observed by the simulator.
func (simulator *Simulator) Epoch() Epoch {
	simulator.mu.Lock()
	defer simulator.mu.Unlock()
	return simulator.epoch
}

func (simulator *Simulator) addObserverLocked(id NodeID) (*Replica, error) {
	if _, exists := simulator.nodes[id]; exists {
		return nil, newError(CodeInvalidArgument, fmt.Sprintf("node %s already exists", id))
	}
	leaderID, exists := simulator.leaderLocked()
	if !exists {
		return nil, newError(CodeNotLeader, "cluster has no leader")
	}
	leader := simulator.nodes[leaderID]
	voters := leader.ActiveVoters()
	if voters.Contains(id) {
		return nil, newError(CodeVoterAlreadyVoter, fmt.Sprintf("node %s is already a configured voter", id))
	}

	observer := NewReplica(id, voters, simulator.options...)
	simulator.nodes[id] = observer
	simulator.reachable[id] = true

	snapshot, snapshotErr := leader.CreateSnapshot(nil)
	if snapshotErr == nil && snapshot.Offset >= 0 {
		if installErr := observer.InstallSnapshot(snapshot); installErr != nil {
			delete(simulator.nodes, id)
			delete(simulator.reachable, id)
			return nil, installErr
		}
	}
	_ = leader.SetNextOffsetFor(id, observer.LogEnd()+1)
	if err := simulator.syncUntilStableLocked(); err != nil {
		delete(simulator.nodes, id)
		delete(simulator.reachable, id)
		return nil, err
	}
	return observer, nil
}

func (simulator *Simulator) syncUntilStableLocked() error {
	for round := 0; round < 256; round++ {
		progress, err := simulator.syncRoundLocked()
		if err != nil {
			return err
		}
		if !progress {
			return nil
		}
	}
	return newError(CodeNotConverged, "simulation exceeded replication round limit")
}

func (simulator *Simulator) syncRoundLocked() (bool, error) {
	leaderID, exists := simulator.leaderLocked()
	if !exists {
		return false, nil
	}
	leader := simulator.nodes[leaderID]
	highWatermark := leader.HighWatermark()
	leaderEpoch := leader.Epoch()
	progress := false

	for _, targetID := range simulator.sortedNodeIDsLocked() {
		if targetID == leaderID {
			continue
		}
		if !simulator.reachable[targetID] {
			continue
		}
		target := simulator.nodes[targetID]
		if target.LogEnd() < highWatermark {
			snapshot, err := leader.CreateSnapshot(nil)
			if err != nil {
				return progress, err
			}
			if snapshot.Offset >= 0 {
				if err := target.InstallSnapshot(snapshot); err != nil {
					return progress, err
				}
				_ = leader.SetNextOffsetFor(targetID, target.LogEnd()+1)
				progress = true
			}
		}

		next := leader.NextOffsetFor(targetID)
		request, err := leader.BuildAppendEntries(next, simulator.maxEntries)
		if err != nil {
			if ErrorCodeOf(err) == CodeNeedSnapshot {
				snapshot, snapshotErr := leader.CreateSnapshot(nil)
				if snapshotErr != nil {
					return progress, snapshotErr
				}
				if installErr := target.InstallSnapshot(snapshot); installErr != nil {
					return progress, installErr
				}
				_ = leader.SetNextOffsetFor(targetID, target.LogEnd()+1)
				progress = true
				continue
			}
			return progress, err
		}

		beforeEnd := target.LogEnd()
		beforeHighWatermark := leader.HighWatermark()
		beforeNext := leader.NextOffsetFor(targetID)
		response := target.HandleAppend(request)
		if responseErr := leader.HandleAppendResponse(response); responseErr != nil {
			if ErrorCodeOf(responseErr) == CodeNotLeader {
				return true, nil
			}
			return progress, responseErr
		}
		if target.LogEnd() != beforeEnd ||
			leader.HighWatermark() != beforeHighWatermark ||
			leader.NextOffsetFor(targetID) != beforeNext {
			progress = true
		}
		if leader.Role() != RoleLeader || leader.Epoch() != leaderEpoch {
			return true, nil
		}
	}
	return progress, nil
}

func (simulator *Simulator) leaderLocked() (NodeID, bool) {
	var (
		bestID    NodeID
		bestEpoch Epoch
		found     bool
	)
	for _, id := range simulator.sortedNodeIDsLocked() {
		node := simulator.nodes[id]
		if node.Role() != RoleLeader {
			continue
		}
		if !found || node.Epoch() > bestEpoch {
			bestID = id
			bestEpoch = node.Epoch()
			found = true
		}
	}
	return bestID, found
}

func (simulator *Simulator) sortedNodeIDsLocked() []NodeID {
	ids := make([]NodeID, 0, len(simulator.nodes))
	for id := range simulator.nodes {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(left, right int) bool {
		return ids[left] < ids[right]
	})
	return ids
}

func (simulator *Simulator) nextEpochLocked() Epoch {
	next := simulator.epoch + 1
	for _, node := range simulator.nodes {
		if node.Epoch()+1 > next {
			next = node.Epoch() + 1
		}
	}
	simulator.epoch = next
	return next
}
