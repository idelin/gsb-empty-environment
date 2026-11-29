package kraft

import (
	"bytes"
	"testing"
)

func TestSnapshotEmbedsCommittedVoters(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(1, 2, 3)
	if _, err := simulator.Elect(1); err != nil {
		t.Fatalf("elect leader: %v", err)
	}
	if _, err := simulator.Append([]byte("before-membership")); err != nil {
		t.Fatalf("append before membership: %v", err)
	}
	if err := simulator.AddObserver(4); err != nil {
		t.Fatalf("add observer: %v", err)
	}
	votersOffset, err := simulator.AddVoter(4)
	if err != nil {
		t.Fatalf("add voter: %v", err)
	}

	leader, _ := simulator.Node(1)
	committedVoters := leader.CommittedVoters()
	if !committedVoters.Contains(4) {
		t.Fatalf("committed voters = %s; missing 4", committedVoters)
	}
	snapshot, err := leader.CreateSnapshot([]byte("application-state"))
	if err != nil {
		t.Fatalf("create snapshot: %v", err)
	}
	if snapshot.Offset != leader.HighWatermark() {
		t.Fatalf("snapshot offset = %d; HW = %d", snapshot.Offset, leader.HighWatermark())
	}
	if snapshot.VotersOffset != votersOffset {
		t.Fatalf("snapshot voters offset = %d; want %d", snapshot.VotersOffset, votersOffset)
	}
	if !snapshot.Voters.Equal(committedVoters) {
		t.Fatalf("snapshot voters = %s; committed voters = %s", snapshot.Voters, committedVoters)
	}
	if !bytes.Equal(snapshot.Data, []byte("application-state")) {
		t.Fatalf("snapshot data = %q", snapshot.Data)
	}
}

func TestSnapshotExcludesUncommittedVotersRecord(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(1, 2, 3)
	if _, err := simulator.Elect(1); err != nil {
		t.Fatalf("elect leader: %v", err)
	}
	if err := simulator.AddObserver(4); err != nil {
		t.Fatalf("add observer: %v", err)
	}
	leader, _ := simulator.Node(1)
	offset, err := leader.AddVoter(4)
	if err != nil {
		t.Fatalf("append uncommitted voter record: %v", err)
	}

	snapshot, err := leader.CreateSnapshot(nil)
	if err != nil {
		t.Fatalf("create snapshot: %v", err)
	}
	if snapshot.Offset >= offset {
		t.Fatalf("snapshot offset %d includes uncommitted record %d", snapshot.Offset, offset)
	}
	if snapshot.Voters.Contains(4) {
		t.Fatalf("snapshot voters = %s; uncommitted voter 4 must not be included", snapshot.Voters)
	}
}

func TestLaggingNodeInstallsSnapshotAndRestoresConfiguration(t *testing.T) {
	t.Parallel()

	simulator := NewSimulatorFromIDs(1, 2, 3)
	if _, err := simulator.Elect(1); err != nil {
		t.Fatalf("elect leader: %v", err)
	}
	if _, err := simulator.Append([]byte("first")); err != nil {
		t.Fatalf("append first: %v", err)
	}
	if err := simulator.AddObserver(4); err != nil {
		t.Fatalf("add observer: %v", err)
	}
	if _, err := simulator.AddVoter(4); err != nil {
		t.Fatalf("add voter: %v", err)
	}
	if _, err := simulator.Append([]byte("second")); err != nil {
		t.Fatalf("append second: %v", err)
	}

	leader, _ := simulator.Node(1)
	snapshot, err := leader.CreateSnapshot([]byte("snapshot-state"))
	if err != nil {
		t.Fatalf("create snapshot: %v", err)
	}

	lagging := NewReplica(4, NewVoterSet(1, 2, 3), WithInitialEpoch(1))
	oldEntry := LogEntry{
		Offset: 0,
		Epoch:  1,
		Type:   EntryCommand,
		Data:   []byte("stale-local-entry"),
	}
	appendResponse := lagging.HandleAppend(AppendEntriesRequest{
		Epoch:         1,
		Leader:        1,
		PrevLogOffset: NoOffset,
		PrevLogEpoch:  0,
		Entries:       []LogEntry{oldEntry},
		LeaderCommit:  NoOffset,
	})
	if !appendResponse.Success {
		t.Fatalf("prime stale log: %+v", appendResponse)
	}

	if err := lagging.InstallSnapshot(snapshot); err != nil {
		t.Fatalf("install snapshot: %v", err)
	}
	if !lagging.ActiveVoters().Equal(snapshot.Voters) {
		t.Fatalf("active voters = %s; snapshot voters = %s", lagging.ActiveVoters(), snapshot.Voters)
	}
	if !lagging.CommittedVoters().Contains(4) {
		t.Fatalf("restored committed voters = %s; missing node 4", lagging.CommittedVoters())
	}
	if lagging.LogStart() != snapshot.Offset+1 {
		t.Fatalf("log start = %d; want %d", lagging.LogStart(), snapshot.Offset+1)
	}
	if lagging.LogEnd() != snapshot.Offset {
		t.Fatalf("log end = %d; want snapshot offset %d", lagging.LogEnd(), snapshot.Offset)
	}
	if lagging.HighWatermark() != snapshot.Offset {
		t.Fatalf("high watermark = %d; want %d", lagging.HighWatermark(), snapshot.Offset)
	}
	if _, exists := lagging.EntryAt(0); exists {
		t.Fatal("stale local log entry survived snapshot installation")
	}
	installed, exists := lagging.InstalledSnapshot()
	if !exists || !installed.Voters.Equal(snapshot.Voters) || !bytes.Equal(installed.Data, snapshot.Data) {
		t.Fatalf("installed snapshot = %+v, %v", installed, exists)
	}
}

func TestRestoreReplicaFromSnapshot(t *testing.T) {
	t.Parallel()

	snapshot := Snapshot{
		Offset:       7,
		Epoch:        3,
		Voters:       NewVoterSet(1, 2, 3),
		VotersOffset: 5,
		Data:         []byte("restored"),
	}
	replica, err := NewReplicaFromSnapshot(2, snapshot)
	if err != nil {
		t.Fatalf("restore replica: %v", err)
	}
	if replica.Role() != RoleFollower {
		t.Fatalf("restored role = %s; want follower", replica.Role())
	}
	if replica.Epoch() != 3 {
		t.Fatalf("restored epoch = %d; want 3", replica.Epoch())
	}
	if replica.LogStart() != 8 || replica.LogEnd() != 7 {
		t.Fatalf("restored log range = [%d,%d]; want [8,7]", replica.LogStart(), replica.LogEnd())
	}
}

func TestSnapshotDiscardsConflictingUncommittedSuffix(t *testing.T) {
	t.Parallel()

	voters := NewVoterSet(1, 2, 3)
	replica := NewReplica(2, voters, WithInitialEpoch(1))
	response := replica.HandleAppend(AppendEntriesRequest{
		Epoch:         2,
		Leader:        1,
		PrevLogOffset: NoOffset,
		PrevLogEpoch:  0,
		Entries: []LogEntry{{
			Offset: 0,
			Epoch:  2,
			Type:   EntryCommand,
			Data:   []byte("uncommitted-conflict"),
		}},
		LeaderCommit: NoOffset,
	})
	if !response.Success {
		t.Fatalf("seed conflicting suffix: %+v", response)
	}

	snapshot := Snapshot{
		Offset:       0,
		Epoch:        1,
		Voters:       voters,
		VotersOffset: NoOffset,
		Data:         []byte("snapshot"),
	}
	if err := replica.InstallSnapshot(snapshot); err != nil {
		t.Fatalf("install snapshot over uncommitted suffix: %v", err)
	}
	if _, exists := replica.EntryAt(0); exists {
		t.Fatal("conflicting uncommitted suffix survived snapshot installation")
	}
	if replica.LogStart() != 1 || replica.LogEnd() != 0 {
		t.Fatalf("log range = [%d,%d]; want [1,0]", replica.LogStart(), replica.LogEnd())
	}
}
