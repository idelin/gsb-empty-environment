package kraft

import (
	"errors"
	"testing"
)

func TestSingleUncommittedVoterChangeGate(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(1, 2, 3)
	if _, err := simulator.Elect(1); err != nil {
		t.Fatalf("elect leader: %v", err)
	}
	if err := simulator.AddObserver(4); err != nil {
		t.Fatalf("add observer 4: %v", err)
	}
	if err := simulator.AddObserver(5); err != nil {
		t.Fatalf("add observer 5: %v", err)
	}

	leader, _ := simulator.Node(1)
	firstOffset, err := leader.AddVoter(4)
	if err != nil {
		t.Fatalf("first AddVoter: %v", err)
	}
	if !leader.ActiveVoters().Contains(4) {
		t.Fatal("appended VotersRecord was not activated immediately")
	}
	if leader.HighWatermark() >= firstOffset {
		t.Fatalf("first VotersRecord unexpectedly committed before replication: HW=%d offset=%d", leader.HighWatermark(), firstOffset)
	}
	if !leader.HasUnstableVoterSet() {
		t.Fatal("leader does not report an unstable voter set")
	}

	if _, err := leader.AddVoter(5); !errors.Is(err, ErrUnstableVoterSet) || ErrorCodeOf(err) != CodeUnstableVoterSet {
		t.Fatalf("concurrent AddVoter error = %v; want UNSTABLE_VOTER_SET", err)
	}
	if _, err := leader.RemoveVoter(2); !errors.Is(err, ErrUnstableVoterSet) || ErrorCodeOf(err) != CodeUnstableVoterSet {
		t.Fatalf("concurrent RemoveVoter error = %v; want UNSTABLE_VOTER_SET", err)
	}

	nodeTwo, _ := simulator.Node(2)
	request, err := leader.BuildAppendEntries(0, 16)
	if err != nil {
		t.Fatalf("build append: %v", err)
	}
	response := nodeTwo.HandleAppend(request)
	if !response.Success {
		t.Fatalf("follower rejected first VotersRecord: %+v", response)
	}
	if !nodeTwo.ActiveVoters().Contains(4) {
		t.Fatal("follower did not activate the appended VotersRecord immediately")
	}
	if nodeTwo.HighWatermark() >= firstOffset {
		t.Fatal("follower committed the VotersRecord without a leader commit watermark")
	}

	if err := simulator.Settle(); err != nil {
		t.Fatalf("settle cluster: %v", err)
	}
	if leader.HighWatermark() < firstOffset {
		t.Fatalf("first VotersRecord did not commit: HW=%d offset=%d", leader.HighWatermark(), firstOffset)
	}
	if leader.HasUnstableVoterSet() {
		t.Fatal("voter set remains unstable after commit")
	}

	if _, err := leader.AddVoter(5); err != nil {
		t.Fatalf("second membership change after commit: %v", err)
	}
	if leader.ActiveVoters().Len() != 5 {
		t.Fatalf("active voters = %s; want five voters", leader.ActiveVoters())
	}
}

func TestAddVoterCatchUpGateRejectsLaggingObserver(t *testing.T) {
	t.Parallel()

	simulator := NewSimulator(NewVoterSet(1, 2, 3), WithCaughtUpThreshold(0))
	if _, err := simulator.Elect(1); err != nil {
		t.Fatalf("elect leader: %v", err)
	}
	if err := simulator.AddObserver(4); err != nil {
		t.Fatalf("add observer: %v", err)
	}
	simulator.SetReachable(4, false)
	for index := 0; index < 4; index++ {
		if _, err := simulator.Append([]byte{byte(index)}); err != nil {
			t.Fatalf("append %d: %v", index, err)
		}
	}

	leader, _ := simulator.Node(1)
	lagging, _ := simulator.Node(4)
	if lagging.LogEnd() >= leader.LogEnd() {
		t.Fatalf("lagging observer end %d >= leader end %d", lagging.LogEnd(), leader.LogEnd())
	}
	if _, err := leader.AddVoter(4); !errors.Is(err, ErrVoterNotCaughtUp) || ErrorCodeOf(err) != CodeVoterNotCaughtUp {
		t.Fatalf("lagging AddVoter error = %v; want VOTER_NOT_CAUGHT_UP", err)
	}
	if leader.ActiveVoters().Contains(4) {
		t.Fatal("lagging observer was added to the voter set")
	}

	simulator.SetReachable(4, true)
	if err := simulator.Settle(); err != nil {
		t.Fatalf("catch observer up: %v", err)
	}
	if lagging.LogEnd() != leader.LogEnd() {
		t.Fatalf("observer end = %d; leader end = %d", lagging.LogEnd(), leader.LogEnd())
	}
	if _, err := leader.AddVoter(4); err != nil {
		t.Fatalf("AddVoter after catch-up: %v", err)
	}
	if !leader.ActiveVoters().Contains(4) {
		t.Fatal("caught-up observer was not promoted")
	}
}

func TestAddVoterRequiresObserverEvidence(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(1, 2, 3)
	if _, err := simulator.Elect(1); err != nil {
		t.Fatalf("elect leader: %v", err)
	}
	leader, _ := simulator.Node(1)
	if _, err := leader.AddVoter(9); !errors.Is(err, ErrVoterNotCaughtUp) {
		t.Fatalf("AddVoter without observation error = %v; want ErrVoterNotCaughtUp", err)
	}
}

func TestObserverCannotVote(t *testing.T) {
	t.Parallel()

	voters := NewVoterSet(1, 2, 3)
	observer := NewReplica(4, voters, WithInitialEpoch(3))
	response := observer.HandleVote(VoteRequest{
		Epoch:         4,
		Candidate:     1,
		LastLogOffset: NoOffset,
		LastLogEpoch:  0,
	})
	if response.Granted || response.Code != CodeVoterNotEligible {
		t.Fatalf("observer vote response = %+v; want VOTER_NOT_ELIGIBLE", response)
	}
}

func TestAppendRejectsInvalidVotersRecord(t *testing.T) {
	t.Parallel()

	voters := NewVoterSet(1, 2, 3)
	follower := NewReplica(2, voters, WithInitialEpoch(1))
	response := follower.HandleAppend(AppendEntriesRequest{
		Epoch:         1,
		Leader:        1,
		PrevLogOffset: NoOffset,
		PrevLogEpoch:  0,
		Entries: []LogEntry{{
			Offset: 0,
			Epoch:  1,
			Type:   EntryVotersRecord,
			Voters: NewVoterSet(1, 2, 3, 4, 5),
		}},
		LeaderCommit: NoOffset,
	})
	if response.Success || response.Code != CodeInvalidVoterSet {
		t.Fatalf("invalid voter record response = %+v; want INVALID_VOTER_SET", response)
	}
	if follower.LogEnd() != NoOffset {
		t.Fatalf("invalid voter record was appended at %d", follower.LogEnd())
	}
}

func TestLeaderSelfRemovalResignsWithoutSplitBrain(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(1, 2, 3)
	oldEpoch, err := simulator.Elect(1)
	if err != nil {
		t.Fatalf("elect leader: %v", err)
	}

	removeOffset, err := simulator.RemoveVoter(1)
	if err != nil {
		t.Fatalf("leader self-removal: %v", err)
	}
	oldLeader, _ := simulator.Node(1)
	if oldLeader.Role() != RoleResigned {
		t.Fatalf("old leader role = %s; want resigned", oldLeader.Role())
	}
	if !oldLeader.ElectionPending() {
		t.Fatal("resigned leader did not request a new election")
	}
	if oldLeader.HighWatermark() < removeOffset {
		t.Fatalf("self-removal did not commit before resigning: HW=%d offset=%d", oldLeader.HighWatermark(), removeOffset)
	}
	if _, err := oldLeader.Append([]byte("after-removal")); !errors.Is(err, ErrResigned) {
		t.Fatalf("resigned leader append error = %v; want ErrResigned", err)
	}
	if _, exists := simulator.Leader(); exists {
		t.Fatal("cluster still reports a leader after self-removal")
	}

	if _, err := simulator.Elect(2); err != nil {
		t.Fatalf("elect replacement leader: %v", err)
	}
	newLeaderID, exists := simulator.Leader()
	if !exists || newLeaderID != 2 {
		t.Fatalf("new leader = %s, %v; want 2, true", newLeaderID, exists)
	}
	nodeTwo, _ := simulator.Node(2)
	staleAppend := nodeTwo.HandleAppend(AppendEntriesRequest{
		Epoch:         oldEpoch,
		Leader:        1,
		PrevLogOffset: removeOffset,
		PrevLogEpoch:  oldEpoch,
		LeaderCommit:  removeOffset,
	})
	if staleAppend.Success || staleAppend.Code != CodeStaleEpoch {
		t.Fatalf("old epoch append response = %+v; want STALE_EPOCH", staleAppend)
	}
	if oldLeader.Role() == RoleLeader {
		t.Fatal("removed leader still reports RoleLeader")
	}
}

func TestSelfRemovingLeaderWaitsForNewQuorum(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(1, 2, 3)
	if _, err := simulator.Elect(1); err != nil {
		t.Fatalf("elect leader: %v", err)
	}
	leader, _ := simulator.Node(1)
	removeOffset, err := leader.RemoveVoter(1)
	if err != nil {
		t.Fatalf("leader self-removal: %v", err)
	}
	if leader.Role() != RoleLeader {
		t.Fatalf("leader resigned before removal committed: role=%s", leader.Role())
	}
	if leader.HighWatermark() >= removeOffset {
		t.Fatalf("removal committed without follower replication: HW=%d offset=%d", leader.HighWatermark(), removeOffset)
	}

	simulator.SetReachable(3, false)
	if err := simulator.Settle(); err != nil {
		t.Fatalf("settle with one new voter: %v", err)
	}
	if leader.Role() != RoleLeader {
		t.Fatal("leader resigned with only one of two new-quorum voters acknowledging")
	}

	simulator.SetReachable(3, true)
	if err := simulator.Settle(); err != nil {
		t.Fatalf("settle with full new quorum: %v", err)
	}
	if leader.Role() != RoleResigned {
		t.Fatalf("leader role = %s; want resigned", leader.Role())
	}
	if leader.HighWatermark() < removeOffset {
		t.Fatalf("removal high watermark = %d; want >= %d", leader.HighWatermark(), removeOffset)
	}
}

func TestRemoveLastVoterRejected(t *testing.T) {
	t.Parallel()

	voters := NewVoterSet(1)
	replica := NewReplica(1, voters, WithInitialEpoch(1))
	if err := replica.StartElection(2); err != nil {
		t.Fatalf("single-node election: %v", err)
	}
	if replica.Role() != RoleLeader {
		t.Fatalf("single node role = %s; want leader", replica.Role())
	}
	if _, err := replica.RemoveVoter(1); !errors.Is(err, ErrInvalidVoterSet) {
		t.Fatalf("remove last voter error = %v; want ErrInvalidVoterSet", err)
	}
}

func TestSingleNodeSimulator(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(7)
	if _, err := simulator.Elect(7); err != nil {
		t.Fatalf("single-node election: %v", err)
	}
	offset, err := simulator.Append([]byte("single"))
	if err != nil {
		t.Fatalf("single-node append: %v", err)
	}
	leader, _ := simulator.Node(7)
	if leader.HighWatermark() < offset {
		t.Fatalf("single-node high watermark = %d; want >= %d", leader.HighWatermark(), offset)
	}
}

func TestLaggingVoterCatchesUpAfterElection(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(1, 2, 3)
	if _, err := simulator.Elect(1); err != nil {
		t.Fatalf("elect leader: %v", err)
	}
	if _, err := simulator.Append([]byte("first")); err != nil {
		t.Fatalf("append first: %v", err)
	}
	simulator.SetReachable(3, false)
	if _, err := simulator.Append([]byte("second")); err != nil {
		t.Fatalf("append second: %v", err)
	}
	simulator.SetReachable(3, true)

	if _, err := simulator.Elect(2); err != nil {
		t.Fatalf("reelect leader: %v", err)
	}
	leader, _ := simulator.Node(2)
	lagging, _ := simulator.Node(3)
	if lagging.LogEnd() != leader.LogEnd() {
		t.Fatalf("lagging voter end = %d; leader end = %d", lagging.LogEnd(), leader.LogEnd())
	}
}
