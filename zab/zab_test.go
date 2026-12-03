package zab_test

import (
	"errors"
	"math"
	"reflect"
	"testing"

	"prescreen.local/ps-e5ab9148e8/zab"
)

func zxid(epoch, counter uint32) zab.ZXID {
	return zab.NewZXID(epoch, counter)
}

func testEntry(epoch, counter uint32, payload string) zab.Entry {
	return zab.Entry{ZXID: zxid(epoch, counter), Payload: []byte(payload)}
}

func mustHistory(t *testing.T, entries ...zab.Entry) *zab.LeaderHistory {
	t.Helper()
	history, err := zab.NewLeaderHistory(entries)
	if err != nil {
		t.Fatalf("NewLeaderHistory: %v", err)
	}
	return history
}

func requireOperations(t *testing.T, plan *zab.SyncPlan, want ...zab.MessageType) {
	t.Helper()
	if plan == nil {
		t.Fatal("sync plan is nil")
	}
	got := plan.Operations()
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("operations = %v, want %v (plan reasons: %+v)", got, want, plan.Instructions)
	}
}

func assertSameLog(t *testing.T, want *zab.Log, got *zab.Log) {
	t.Helper()
	if want.Fingerprint() != got.Fingerprint() {
		t.Fatalf("log fingerprints differ: want %x, got %x", want.Fingerprint(), got.Fingerprint())
	}
	if want.CommittedThrough() != got.CommittedThrough() {
		t.Fatalf("committed through = %s, want %s", got.CommittedThrough(), want.CommittedThrough())
	}
	if !reflect.DeepEqual(want.Entries(), got.Entries()) {
		t.Fatalf("log entries differ:\nwant %+v\ngot  %+v", want.Entries(), got.Entries())
	}
}

func TestZXIDEncodingAndEpochOrder(t *testing.T) {
	z := zxid(1, 7)
	if uint64(z) != uint64(1)<<32|7 {
		t.Fatalf("packed zxid = %#x", uint64(z))
	}
	if z.Epoch() != 1 || z.Counter() != 7 {
		t.Fatalf("decode = epoch %d counter %d", z.Epoch(), z.Counter())
	}
	if !zxid(2, 0).IsEpochBoundary() || zxid(2, 1).IsEpochBoundary() {
		t.Fatal("epoch boundary detection failed")
	}
	if zab.CompareZXID(zxid(1, math.MaxUint32), zxid(2, 0)) != -1 {
		t.Fatal("epoch boundary must order after the previous epoch's maximum counter")
	}
	next, err := zab.NextZXID(zxid(1, 42))
	if err != nil || next != zxid(1, 43) {
		t.Fatalf("NextZXID = %s, %v", next, err)
	}
	if _, err := zab.NextEpochBoundary(math.MaxUint32); !errors.Is(err, zab.ErrEpochOverflow) {
		t.Fatalf("epoch overflow error = %v, want ErrEpochOverflow", err)
	}
	if _, err := zab.NextZXID(zxid(1, math.MaxUint32)); !errors.Is(err, zab.ErrCounterOverflow) {
		t.Fatalf("counter overflow error = %v, want ErrCounterOverflow", err)
	}
}

func TestDiscoveryBuildsStrictNextEpoch(t *testing.T) {
	discovery := zab.NewDiscovery(3)
	reports := []zab.EpochMessage{
		{Type: zab.CEPOCH, Observation: zab.EpochObservation{NodeID: "leader", Epoch: 2, LastZXID: zxid(2, 3)}},
		{Type: zab.ACKEPOCH, Observation: zab.EpochObservation{NodeID: "follower-1", Epoch: 2, LastZXID: zxid(2, 2)}},
		{Type: zab.ACKEPOCH, Observation: zab.EpochObservation{NodeID: "follower-2", Epoch: 1, LastZXID: zxid(1, 9)}},
	}
	for _, message := range reports {
		if err := discovery.ReceiveMessage(message); err != nil {
			t.Fatalf("ReceiveMessage(%s): %v", message.Type, err)
		}
	}

	result, err := discovery.Complete()
	if err != nil {
		t.Fatalf("Complete: %v", err)
	}
	if result.Quorum != 2 || len(result.Participants) != 3 {
		t.Fatalf("unexpected discovery counts: quorum=%d participants=%d", result.Quorum, len(result.Participants))
	}
	if result.OldMaxEpoch != 2 || result.NewEpochNumber != 3 {
		t.Fatalf("epochs oldMax=%d new=%d", result.OldMaxEpoch, result.NewEpochNumber)
	}
	if result.NewEpoch != zxid(3, 0) || result.NewEpoch.Counter() != 0 {
		t.Fatalf("new epoch boundary = %s, want %s", result.NewEpoch, zxid(3, 0))
	}
	if len(result.CEpochNodes) != 1 || result.CEpochNodes[0] != "leader" {
		t.Fatalf("CEpoch nodes = %v", result.CEpochNodes)
	}
	if len(result.AckEpochNodes) != 2 {
		t.Fatalf("AckEpoch nodes = %v", result.AckEpochNodes)
	}

	if _, err := zab.NewDiscovery(3).Complete(); !errors.Is(err, zab.ErrQuorum) {
		t.Fatalf("empty Complete error = %v, want ErrQuorum", err)
	}

	conflicting := zab.NewDiscovery(2)
	if err := conflicting.ReceiveCEpoch(zab.EpochObservation{NodeID: "n1", Epoch: 1}); err != nil {
		t.Fatal(err)
	}
	if err := conflicting.ReceiveAckEpoch(zab.EpochObservation{NodeID: "n1", Epoch: 2}); !errors.Is(err, zab.ErrConflictingEpochReport) {
		t.Fatalf("conflicting report error = %v, want ErrConflictingEpochReport", err)
	}

	boundary, nextEpoch, err := zab.NextEpochFromReports([]uint32{5, 4, 5, 3})
	if err != nil || nextEpoch != 6 || boundary != zxid(6, 0) {
		t.Fatalf("NextEpochFromReports = %s,%d,%v", boundary, nextEpoch, err)
	}
}

func TestSyncDecisionDiffTruncSnapAndSafety(t *testing.T) {
	entry1 := testEntry(1, 1, "metadata:/a=1")
	entry2 := testEntry(1, 2, "metadata:/b=2")
	entry3 := testEntry(1, 3, "metadata:/c=3")
	entry4 := testEntry(1, 4, "metadata:/d=4")
	leaderEntries := []zab.Entry{entry1, entry2, entry3, entry4}

	leaderLog, err := zab.NewLogFromEntries(leaderEntries, zxid(1, 4))
	if err != nil {
		t.Fatal(err)
	}
	history := mustHistory(t, leaderEntries...)
	planner := zab.NewSyncPlanner(history).WithNewEpoch(zxid(2, 0))

	t.Run("up to date emits no operation", func(t *testing.T) {
		peerLog, err := zab.NewLogFromEntries(leaderEntries, zxid(1, 4))
		if err != nil {
			t.Fatal(err)
		}
		plan, err := planner.Plan(zab.PeerStateFromLog("up-to-date", peerLog))
		if err != nil {
			t.Fatal(err)
		}
		if !plan.UpToDate || len(plan.Instructions) != 0 {
			t.Fatalf("plan = %+v, want up-to-date", plan)
		}
	})

	t.Run("lagging follower receives exact DIFF", func(t *testing.T) {
		peerLog, err := zab.NewLogFromEntries([]zab.Entry{entry1, entry2}, zxid(1, 2))
		if err != nil {
			t.Fatal(err)
		}
		plan, err := planner.Plan(zab.PeerStateFromLog("lag", peerLog))
		if err != nil {
			t.Fatal(err)
		}
		requireOperations(t, plan, zab.DIFF)
		diff := plan.Instructions[0]
		if diff.Boundary != zxid(1, 4) {
			t.Fatalf("DIFF boundary = %s, want maxCommittedLog %s", diff.Boundary, zxid(1, 4))
		}
		if len(diff.Entries) != 2 || !diff.Entries[0].Equal(entry3) || !diff.Entries[1].Equal(entry4) {
			t.Fatalf("DIFF entries = %+v, want %+v and %+v", diff.Entries, entry3, entry4)
		}
		if err := plan.Apply(peerLog); err != nil {
			t.Fatalf("Apply: %v", err)
		}
		assertSameLog(t, leaderLog, peerLog)
	})

	t.Run("extra uncommitted tail receives TRUNC", func(t *testing.T) {
		peerLog, err := zab.NewLogFromEntries(leaderEntries, zxid(1, 4))
		if err != nil {
			t.Fatal(err)
		}
		fork := testEntry(1, 5, "uncommitted-fork-tail")
		if err := peerLog.Append(fork); err != nil {
			t.Fatal(err)
		}
		plan, err := planner.Plan(zab.PeerStateFromLog("fork-tail", peerLog))
		if err != nil {
			t.Fatal(err)
		}
		requireOperations(t, plan, zab.TRUNC)
		if plan.Instructions[0].Boundary != zxid(1, 4) {
			t.Fatalf("TRUNC boundary = %s, want %s", plan.Instructions[0].Boundary, zxid(1, 4))
		}
		if err := plan.Apply(peerLog); err != nil {
			t.Fatalf("Apply: %v", err)
		}
		assertSameLog(t, leaderLog, peerLog)
	})

	t.Run("conflicting fork gets TRUNC then precise DIFF", func(t *testing.T) {
		peerEntries := []zab.Entry{
			entry1,
			entry2,
			testEntry(1, 3, "FORBIDDEN-CONFLICT-C"),
			testEntry(1, 4, "FORBIDDEN-CONFLICT-D"),
			testEntry(1, 5, "FORBIDDEN-EXTRA-E"),
		}
		peerLog, err := zab.NewLogFromEntries(peerEntries, zxid(1, 2))
		if err != nil {
			t.Fatal(err)
		}
		plan, err := planner.Plan(zab.PeerStateFromLog("conflicting-fork", peerLog))
		if err != nil {
			t.Fatal(err)
		}
		requireOperations(t, plan, zab.TRUNC, zab.DIFF)
		if plan.CommonThrough != zxid(1, 2) {
			t.Fatalf("common through = %s, want %s", plan.CommonThrough, zxid(1, 2))
		}
		if plan.Instructions[0].Boundary != zxid(1, 2) {
			t.Fatalf("TRUNC boundary = %s", plan.Instructions[0].Boundary)
		}
		diffEntries := plan.Instructions[1].Entries
		if len(diffEntries) != 2 || !diffEntries[0].Equal(entry3) || !diffEntries[1].Equal(entry4) {
			t.Fatalf("DIFF entries = %+v, want leader c3/c4", diffEntries)
		}
		if err := plan.Apply(peerLog); err != nil {
			t.Fatalf("Apply: %v", err)
		}
		assertSameLog(t, leaderLog, peerLog)
	})

	t.Run("below minCommittedLog receives SNAP", func(t *testing.T) {
		compactedHistory, err := zab.NewLeaderHistory([]zab.Entry{entry3, entry4})
		if err != nil {
			t.Fatal(err)
		}
		compactedHistory.Snapshot = zab.NewSnapshot(zxid(1, 4), leaderEntries)
		snapPlanner := zab.NewSyncPlanner(compactedHistory)

		oldPeerLog, err := zab.NewLogFromEntries([]zab.Entry{entry1, entry2}, zxid(1, 2))
		if err != nil {
			t.Fatal(err)
		}
		plan, err := snapPlanner.Plan(zab.PeerStateFromLog("ancient", oldPeerLog))
		if err != nil {
			t.Fatal(err)
		}
		requireOperations(t, plan, zab.SNAP)
		if plan.Instructions[0].Snapshot == nil || plan.Instructions[0].Snapshot.LastZXID != zxid(1, 4) {
			t.Fatalf("snapshot instruction = %+v", plan.Instructions[0])
		}
		if err := plan.Apply(oldPeerLog); err != nil {
			t.Fatalf("Apply snapshot: %v", err)
		}
		assertSameLog(t, leaderLog, oldPeerLog)

		emptyPlan, err := snapPlanner.Plan(zab.PeerStateFromLog("new-node", zab.NewLog()))
		if err != nil {
			t.Fatal(err)
		}
		requireOperations(t, emptyPlan, zab.SNAP)
	})

	t.Run("committed conflict is rejected and cannot be truncated", func(t *testing.T) {
		committedConflict := []zab.Entry{
			entry1,
			entry2,
			testEntry(1, 3, "COMMITTED-CONFLICT"),
			testEntry(1, 4, "COMMITTED-CONFLICT"),
		}
		peerLog, err := zab.NewLogFromEntries(committedConflict, zxid(1, 4))
		if err != nil {
			t.Fatal(err)
		}
		_, err = planner.Plan(zab.PeerStateFromLog("unsafe", peerLog))
		if !errors.Is(err, zab.ErrCommittedDivergence) {
			t.Fatalf("Plan error = %v, want ErrCommittedDivergence", err)
		}
		if _, err := peerLog.Truncate(zxid(1, 2)); !errors.Is(err, zab.ErrTruncateCommitted) {
			t.Fatalf("Truncate committed error = %v, want ErrTruncateCommitted", err)
		}
		if err := leaderLog.Append(testEntry(1, 3, "different-payload-at-same-zxid")); !errors.Is(err, zab.ErrConflictZXID) {
			t.Fatalf("Append conflict error = %v, want ErrConflictZXID", err)
		}

		missingCommitted := zab.PeerState{
			ID:               "missing-committed",
			LastZXID:         zxid(1, 5),
			CommittedThrough: zxid(1, 5),
			Entries: append(cloneTestEntries(leaderEntries),
				testEntry(1, 5, "committed-but-absent-from-leader")),
		}
		_, err = planner.Plan(missingCommitted)
		if !errors.Is(err, zab.ErrCommittedDivergence) {
			t.Fatalf("missing committed Plan error = %v, want ErrCommittedDivergence", err)
		}
	})
}

func cloneTestEntries(entries []zab.Entry) []zab.Entry {
	cloned := make([]zab.Entry, len(entries))
	for i, entry := range entries {
		cloned[i] = entry.Clone()
	}
	return cloned
}

func replicateOneProposal(
	t *testing.T,
	leader *zab.LeaderBroadcast,
	followers []*zab.FollowerBroadcast,
	payload string,
) []zab.CommitMessage {
	t.Helper()
	proposal, immediateCommits, err := leader.Propose([]byte(payload))
	if err != nil {
		t.Fatalf("leader Propose: %v", err)
	}

	acks := make([]zab.AckMessage, 0, len(followers))
	for _, follower := range followers {
		ack, err := follower.HandleProposal(proposal)
		if err != nil {
			t.Fatalf("follower %s HandleProposal: %v", follower.ID(), err)
		}
		acks = append(acks, ack)
	}

	allCommits := append([]zab.CommitMessage{}, immediateCommits...)
	for _, ack := range acks {
		commits, err := leader.HandleAck(ack)
		if err != nil {
			t.Fatalf("leader HandleAck(%s): %v", ack.NodeID, err)
		}
		allCommits = append(allCommits, commits...)
	}

	seen := make(map[zab.ZXID]struct{})
	uniqueCommits := make([]zab.CommitMessage, 0, len(allCommits))
	for _, commit := range allCommits {
		if _, ok := seen[commit.ZXID]; ok {
			continue
		}
		seen[commit.ZXID] = struct{}{}
		uniqueCommits = append(uniqueCommits, commit)
		for _, follower := range followers {
			if err := follower.HandleCommit(commit); err != nil {
				t.Fatalf("follower %s HandleCommit(%s): %v", follower.ID(), commit.ZXID, err)
			}
		}
	}
	return uniqueCommits
}

func TestBroadcastProposalAckCommitOrder(t *testing.T) {
	leaderLog := zab.NewLog()
	leader, err := zab.NewLeaderBroadcast("leader", 3, 2, leaderLog)
	if err != nil {
		t.Fatal(err)
	}
	if leader.Quorum() != 2 {
		t.Fatalf("quorum = %d, want majority of 3 = 2", leader.Quorum())
	}

	followerLogs := []*zab.Log{zab.NewLog(), zab.NewLog()}
	followers := make([]*zab.FollowerBroadcast, 0, len(followerLogs))
	for i, log := range followerLogs {
		follower, err := zab.NewFollowerBroadcast(string(rune('f'+i)), 2, log)
		if err != nil {
			t.Fatal(err)
		}
		followers = append(followers, follower)
	}

	commits1 := replicateOneProposal(t, leader, followers, "epoch-2-tx-1")
	if len(commits1) != 1 || commits1[0].ZXID != zxid(2, 1) {
		t.Fatalf("commits1 = %+v, want [%s]", commits1, zxid(2, 1))
	}
	commits2 := replicateOneProposal(t, leader, followers, "epoch-2-tx-2")
	if len(commits2) != 1 || commits2[0].ZXID != zxid(2, 2) {
		t.Fatalf("commits2 = %+v, want [%s]", commits2, zxid(2, 2))
	}

	if leader.CommittedThrough() != zxid(2, 2) {
		t.Fatalf("leader committed through %s", leader.CommittedThrough())
	}
	for i, log := range followerLogs {
		assertSameLog(t, leaderLog, log)
		if got := log.Entries()[1].Payload; string(got) != "epoch-2-tx-2" {
			t.Fatalf("follower %d last payload = %q", i, got)
		}
	}
}

func TestBroadcastCommitsRemainOrderedWithOutOfOrderAcks(t *testing.T) {
	leaderLog := zab.NewLog()
	leader, err := zab.NewLeaderBroadcastWithQuorum("leader", 5, 3, 1, leaderLog)
	if err != nil {
		t.Fatal(err)
	}

	proposal1, immediate, err := leader.Propose([]byte("first"))
	if err != nil || len(immediate) != 0 {
		t.Fatalf("Propose first = %+v, %v; immediate commits %+v", proposal1, err, immediate)
	}
	proposal2, _, err := leader.Propose([]byte("second"))
	if err != nil {
		t.Fatal(err)
	}

	for _, node := range []string{"f1", "f2"} {
		if _, err := leader.HandleAck(zab.AckMessage{NodeID: node, ZXID: proposal2.ZXID}); err != nil {
			t.Fatal(err)
		}
	}
	if leader.CommittedThrough() != zab.InvalidZXID {
		t.Fatalf("later proposal committed ahead of prefix: %s", leader.CommittedThrough())
	}

	var orderedCommits []zab.CommitMessage
	for _, node := range []string{"f1", "f2"} {
		commits, err := leader.HandleAck(zab.AckMessage{NodeID: node, ZXID: proposal1.ZXID})
		if err != nil {
			t.Fatal(err)
		}
		orderedCommits = append(orderedCommits, commits...)
	}
	if len(orderedCommits) != 2 {
		t.Fatalf("ordered commits = %+v, want c1 then c2", orderedCommits)
	}
	if orderedCommits[0].ZXID != proposal1.ZXID || orderedCommits[1].ZXID != proposal2.ZXID {
		t.Fatalf("commit order = %s,%s", orderedCommits[0].ZXID, orderedCommits[1].ZXID)
	}
}

func TestFollowerRejectsCrossEpochMessages(t *testing.T) {
	log := zab.NewLog()
	follower, err := zab.NewFollowerBroadcast("f", 2, log)
	if err != nil {
		t.Fatal(err)
	}

	_, err = follower.HandleProposal(zab.ProposalMessage{ZXID: zxid(1, 1), Payload: []byte("old-epoch")})
	if !errors.Is(err, zab.ErrStaleEpoch) {
		t.Fatalf("old proposal error = %v, want ErrStaleEpoch", err)
	}
	if log.Len() != 0 {
		t.Fatalf("rejected proposal was appended; len=%d", log.Len())
	}
	if err := follower.HandleCommit(zab.CommitMessage{ZXID: zxid(1, 1)}); !errors.Is(err, zab.ErrStaleEpoch) {
		t.Fatalf("old commit error = %v, want ErrStaleEpoch", err)
	}

	leader, err := zab.NewLeaderBroadcast("l", 3, 2, zab.NewLog())
	if err != nil {
		t.Fatal(err)
	}
	_, err = leader.HandleAck(zab.AckMessage{NodeID: "f", ZXID: zxid(1, 1)})
	if !errors.Is(err, zab.ErrStaleEpoch) {
		t.Fatalf("leader old ack error = %v, want ErrStaleEpoch", err)
	}
}
