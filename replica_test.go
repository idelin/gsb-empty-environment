package kraft

import (
	"errors"
	"testing"
)

func TestEpochVoteAndMajorityCommit(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(1, 2, 3)
	epoch, err := simulator.Elect(1)
	if err != nil {
		t.Fatalf("elect leader: %v", err)
	}
	if epoch == 0 {
		t.Fatal("election returned epoch zero")
	}

	leaderID, exists := simulator.Leader()
	if !exists || leaderID != 1 {
		t.Fatalf("leader = %s, %v; want 1, true", leaderID, exists)
	}

	offset, err := simulator.Append([]byte("alpha"))
	if err != nil {
		t.Fatalf("append command: %v", err)
	}
	for _, node := range simulator.Nodes() {
		if node.HighWatermark() < offset {
			t.Fatalf("node %s high watermark %d < committed offset %d", node.ID(), node.HighWatermark(), offset)
		}
		if node.ActiveVoters().Len() != 3 {
			t.Fatalf("node %s active voters = %s", node.ID(), node.ActiveVoters())
		}
	}

	nodeTwo, _ := simulator.Node(2)
	staleVote := nodeTwo.HandleVote(VoteRequest{
		Epoch:         epoch - 1,
		Candidate:     1,
		LastLogOffset: offset,
		LastLogEpoch:  epoch,
	})
	if staleVote.Granted || staleVote.Code != CodeStaleEpoch {
		t.Fatalf("stale vote response = %+v; want STALE_EPOCH rejection", staleVote)
	}

	staleAppend := nodeTwo.HandleAppend(AppendEntriesRequest{
		Epoch:         epoch - 1,
		Leader:        1,
		PrevLogOffset: offset,
		PrevLogEpoch:  epoch,
		LeaderCommit:  offset,
	})
	if staleAppend.Success || staleAppend.Code != CodeStaleEpoch {
		t.Fatalf("stale append response = %+v; want STALE_EPOCH rejection", staleAppend)
	}
}

func TestVoteRequiresCurrentLog(t *testing.T) {
	t.Parallel()

	voters := NewVoterSet(1, 2, 3)
	candidate := NewReplica(1, voters, WithInitialEpoch(4))
	if err := candidate.StartElection(5); err != nil {
		t.Fatalf("start election: %v", err)
	}
	request, err := candidate.ElectionRequest()
	if err != nil {
		t.Fatalf("election request: %v", err)
	}

	follower := NewReplica(2, voters, WithInitialEpoch(5))
	appended := follower.HandleAppend(AppendEntriesRequest{
		Epoch:         5,
		Leader:        1,
		PrevLogOffset: NoOffset,
		PrevLogEpoch:  0,
		Entries: []LogEntry{{
			Offset: 0,
			Epoch:  5,
			Type:   EntryCommand,
			Data:   []byte("newer"),
		}},
		LeaderCommit: NoOffset,
	})
	if !appended.Success {
		t.Fatalf("seed follower log: %+v", appended)
	}
	response := follower.HandleVote(VoteRequest{
		Epoch:         request.Epoch,
		Candidate:     request.Candidate,
		LastLogOffset: request.LastLogOffset,
		LastLogEpoch:  request.LastLogEpoch,
	})
	if response.Granted || response.Code != CodeLogOutOfDate {
		t.Fatalf("vote response = %+v; want LOG_OUT_OF_DATE", response)
	}
}

func TestAppendPreservesEpochVote(t *testing.T) {
	t.Parallel()

	voters := NewVoterSet(1, 2, 3)
	follower := NewReplica(2, voters, WithInitialEpoch(4))
	granted := follower.HandleVote(VoteRequest{
		Epoch:         5,
		Candidate:     1,
		LastLogOffset: NoOffset,
		LastLogEpoch:  0,
	})
	if !granted.Granted {
		t.Fatalf("vote was not granted: %+v", granted)
	}
	accepted := follower.HandleAppend(AppendEntriesRequest{
		Epoch:         5,
		Leader:        1,
		PrevLogOffset: NoOffset,
		PrevLogEpoch:  0,
		LeaderCommit:  NoOffset,
	})
	if !accepted.Success {
		t.Fatalf("append from voted leader failed: %+v", accepted)
	}

	conflicting := follower.HandleAppend(AppendEntriesRequest{
		Epoch:         5,
		Leader:        3,
		PrevLogOffset: NoOffset,
		PrevLogEpoch:  0,
		LeaderCommit:  NoOffset,
	})
	if conflicting.Success || conflicting.Code != CodeConflictingLeader {
		t.Fatalf("conflicting leader append = %+v; want CONFLICTING_LEADER", conflicting)
	}
	secondVote := follower.HandleVote(VoteRequest{
		Epoch:         5,
		Candidate:     3,
		LastLogOffset: NoOffset,
		LastLogEpoch:  0,
	})
	if secondVote.Granted || secondVote.Code != CodeAlreadyVoted {
		t.Fatalf("second vote in same epoch = %+v; want ALREADY_VOTED", secondVote)
	}
}

func TestVoterSetArithmetic(t *testing.T) {
	t.Parallel()

	set := NewVoterSet(3, 1, 2, 3)
	if got := set.Len(); got != 3 {
		t.Fatalf("voter count = %d; want 3", got)
	}
	if got := set.Majority(); got != 2 {
		t.Fatalf("majority = %d; want 2", got)
	}
	if !set.Contains(2) {
		t.Fatal("set does not contain voter 2")
	}
	added := set.With(4)
	if !added.Contains(4) {
		t.Fatal("With(4) did not add voter")
	}
	if set.Contains(4) {
		t.Fatal("With mutated the original set")
	}
	removed := added.Without(1)
	if removed.Contains(1) || removed.Len() != 3 {
		t.Fatalf("Without(1) = %s", removed)
	}
	if _, err := NewVoterSetChecked([]NodeID{1, 1}); !errors.Is(err, ErrInvalidVoterSet) {
		t.Fatalf("duplicate voter error = %v; want ErrInvalidVoterSet", err)
	}
}
