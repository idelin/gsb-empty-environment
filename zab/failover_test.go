package zab_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-e5ab9148e8/zab"
)

type failoverNode struct {
	id       string
	log      *zab.Log
	leader   *zab.LeaderBroadcast
	follower *zab.FollowerBroadcast
}

type failoverCluster struct {
	t     *testing.T
	size  int
	order []string
	nodes map[string]*failoverNode
}

func newFailoverCluster(t *testing.T, ids ...string) *failoverCluster {
	t.Helper()
	cluster := &failoverCluster{
		t:     t,
		size:  len(ids),
		order: append([]string(nil), ids...),
		nodes: make(map[string]*failoverNode, len(ids)),
	}
	for _, id := range ids {
		cluster.nodes[id] = &failoverNode{id: id, log: zab.NewLog()}
	}
	return cluster
}

func (c *failoverCluster) node(id string) *failoverNode {
	c.t.Helper()
	node, ok := c.nodes[id]
	if !ok {
		c.t.Fatalf("unknown cluster node %q", id)
	}
	return node
}

func (c *failoverCluster) startLeader(id string, epoch uint32) {
	c.t.Helper()
	node := c.node(id)
	leader, err := zab.NewLeaderBroadcast(id, c.size, epoch, node.log)
	if err != nil {
		c.t.Fatalf("start leader %s epoch %d: %v", id, epoch, err)
	}
	node.leader = leader
	node.follower = nil
}

func (c *failoverCluster) startFollower(id string, epoch uint32) {
	c.t.Helper()
	node := c.node(id)
	follower, err := zab.NewFollowerBroadcast(id, epoch, node.log)
	if err != nil {
		c.t.Fatalf("start follower %s epoch %d: %v", id, epoch, err)
	}
	node.follower = follower
	node.leader = nil
}

func (c *failoverCluster) crash(id string) {
	c.t.Helper()
	node := c.node(id)
	node.leader = nil
	node.follower = nil
}

func (c *failoverCluster) broadcast(leaderID string, payload string) {
	c.t.Helper()
	leader := c.node(leaderID).leader
	if leader == nil {
		c.t.Fatalf("node %s is not leader", leaderID)
	}
	var followers []*zab.FollowerBroadcast
	for _, id := range c.order {
		if id == leaderID {
			continue
		}
		if follower := c.nodes[id].follower; follower != nil {
			followers = append(followers, follower)
		}
	}
	replicateOneProposal(c.t, leader, followers, payload)
}

func (c *failoverCluster) syncFromLeader(leaderID, peerID string, newEpoch zab.ZXID) *zab.SyncPlan {
	c.t.Helper()
	planner, err := zab.NewLogSyncPlanner(c.node(leaderID).log)
	if err != nil {
		c.t.Fatalf("build planner from %s: %v", leaderID, err)
	}
	plan, err := planner.WithNewEpoch(newEpoch).Plan(zab.PeerStateFromLog(peerID, c.node(peerID).log))
	if err != nil {
		c.t.Fatalf("plan sync %s -> %s: %v", leaderID, peerID, err)
	}
	if err := plan.Apply(c.node(peerID).log); err != nil {
		c.t.Fatalf("apply sync %s -> %s: %v", leaderID, peerID, err)
	}
	return plan
}

func epochMessage(kind zab.MessageType, nodeID string, epoch uint32, last zab.ZXID) zab.EpochMessage {
	return zab.EpochMessage{
		Type:        kind,
		Observation: zab.EpochObservation{NodeID: nodeID, Epoch: epoch, LastZXID: last},
	}
}

func completeFailoverDiscovery(t *testing.T, size int, messages ...zab.EpochMessage) zab.DiscoveryResult {
	t.Helper()
	discovery := zab.NewDiscovery(size)
	for _, message := range messages {
		if err := discovery.ReceiveMessage(message); err != nil {
			t.Fatalf("receive discovery message: %v", err)
		}
	}
	result, err := discovery.Complete()
	if err != nil {
		t.Fatalf("complete discovery: %v", err)
	}
	return result
}

func assertClusterLogsEqual(t *testing.T, cluster *failoverCluster, ids ...string) {
	t.Helper()
	want := cluster.node(ids[0]).log
	for _, id := range ids[1:] {
		assertSameLog(t, want, cluster.node(id).log)
	}
}

// TestMultiRoundLeaderSwitchForkTruncationAndSnapshot drives four leader
// epochs and several stale/divergent replicas. Every surviving replica ends
// with the same committed log fingerprint.
func TestMultiRoundLeaderSwitchForkTruncationAndSnapshot(t *testing.T) {
	cluster := newFailoverCluster(t, "n1", "n2", "n3", "n4", "n5")

	// Round 1: n1 leads epoch 1 and commits three metadata transactions.
	discovery1 := completeFailoverDiscovery(t, cluster.size,
		epochMessage(zab.CEPOCH, "n1", 0, zab.InvalidZXID),
		epochMessage(zab.ACKEPOCH, "n2", 0, zab.InvalidZXID),
		epochMessage(zab.ACKEPOCH, "n3", 0, zab.InvalidZXID),
		epochMessage(zab.ACKEPOCH, "n4", 0, zab.InvalidZXID),
	)
	if discovery1.NewEpochNumber != 1 || discovery1.NewEpoch != zxid(1, 0) {
		t.Fatalf("round 1 epoch = %s", discovery1.NewEpoch)
	}
	cluster.startLeader("n1", 1)
	cluster.startFollower("n2", 1)
	cluster.startFollower("n3", 1)
	cluster.startFollower("n4", 1)
	cluster.broadcast("n1", "metadata:/root=init")
	cluster.broadcast("n1", "metadata:/a=1")
	cluster.broadcast("n1", "metadata:/b=2")
	assertClusterLogsEqual(t, cluster, "n1", "n2", "n3", "n4")

	// n1 accepts an uncommitted epoch-1 tail, then crashes. n4 also has a
	// direct divergent uncommitted tail at the same next counter.
	if _, _, err := cluster.node("n1").leader.Propose([]byte("epoch1-uncommitted-n1-tail")); err != nil {
		t.Fatal(err)
	}
	if err := cluster.node("n4").log.Append(testEntry(1, 4, "n4-divergent-epoch1-tail")); err != nil {
		t.Fatal(err)
	}
	cluster.crash("n1")

	// Round 2: n2 is prospective leader; quorum reports force epoch 2.
	discovery2 := completeFailoverDiscovery(t, cluster.size,
		epochMessage(zab.CEPOCH, "n2", 1, zxid(1, 3)),
		epochMessage(zab.ACKEPOCH, "n3", 1, zxid(1, 3)),
		epochMessage(zab.ACKEPOCH, "n4", 1, zxid(1, 4)),
	)
	if discovery2.NewEpochNumber != 2 || discovery2.NewEpoch.Counter() != 0 {
		t.Fatalf("round 2 epoch = %s", discovery2.NewEpoch)
	}
	cluster.startLeader("n2", 2)
	cluster.startFollower("n3", 2)
	cluster.startFollower("n4", 2)

	planN4Round2 := cluster.syncFromLeader("n2", "n4", discovery2.NewEpoch)
	requireOperations(t, planN4Round2, zab.TRUNC)
	if planN4Round2.Instructions[0].Boundary != zxid(1, 3) {
		t.Fatalf("round 2 n4 trunc boundary = %s", planN4Round2.Instructions[0].Boundary)
	}
	planN3Round2 := cluster.syncFromLeader("n2", "n3", discovery2.NewEpoch)
	if !planN3Round2.UpToDate {
		t.Fatalf("n3 should be up-to-date, got %+v", planN3Round2.Instructions)
	}
	assertClusterLogsEqual(t, cluster, "n2", "n3", "n4")

	cluster.broadcast("n2", "metadata:/epoch2/alpha=A")
	cluster.broadcast("n2", "metadata:/epoch2/beta=B")
	assertClusterLogsEqual(t, cluster, "n2", "n3", "n4")

	// n2 creates an uncommitted epoch-2 tail and crashes. n4 has a conflicting
	// uncommitted record at the same epoch-2 counter.
	if _, _, err := cluster.node("n2").leader.Propose([]byte("epoch2-uncommitted-n2-tail")); err != nil {
		t.Fatal(err)
	}
	if err := cluster.node("n4").log.Append(testEntry(2, 3, "n4-divergent-epoch2-tail")); err != nil {
		t.Fatal(err)
	}
	cluster.crash("n2")

	// Round 3: n3 leads. Stale n1 returns with an epoch-1 tail; n5 is new and
	// empty; n4 carries the epoch-2 fork. Mixed old epochs still select epoch 3.
	discovery3 := completeFailoverDiscovery(t, cluster.size,
		epochMessage(zab.CEPOCH, "n3", 2, zxid(2, 2)),
		epochMessage(zab.ACKEPOCH, "n4", 2, zxid(2, 3)),
		epochMessage(zab.ACKEPOCH, "n1", 1, zxid(1, 4)),
		epochMessage(zab.ACKEPOCH, "n5", 0, zab.InvalidZXID),
	)
	if discovery3.OldMaxEpoch != 2 || discovery3.NewEpochNumber != 3 {
		t.Fatalf("round 3 discovery oldMax=%d new=%d", discovery3.OldMaxEpoch, discovery3.NewEpochNumber)
	}
	cluster.startLeader("n3", 3)
	cluster.startFollower("n1", 3)
	cluster.startFollower("n4", 3)
	cluster.startFollower("n5", 3)

	planN1Round3 := cluster.syncFromLeader("n3", "n1", discovery3.NewEpoch)
	requireOperations(t, planN1Round3, zab.TRUNC, zab.DIFF)
	if planN1Round3.Instructions[0].Boundary != zxid(1, 3) {
		t.Fatalf("n1 trunc boundary = %s", planN1Round3.Instructions[0].Boundary)
	}
	n1Diff := planN1Round3.Instructions[1].Entries
	if len(n1Diff) != 2 || !n1Diff[0].Equal(testEntry(2, 1, "metadata:/epoch2/alpha=A")) ||
		!n1Diff[1].Equal(testEntry(2, 2, "metadata:/epoch2/beta=B")) {
		t.Fatalf("n1 cross-epoch DIFF = %+v", n1Diff)
	}

	planN4Round3 := cluster.syncFromLeader("n3", "n4", discovery3.NewEpoch)
	requireOperations(t, planN4Round3, zab.TRUNC)
	if planN4Round3.Instructions[0].Boundary != zxid(2, 2) {
		t.Fatalf("n4 round 3 trunc boundary = %s, want %s", planN4Round3.Instructions[0].Boundary, zxid(2, 2))
	}

	planN5Round3 := cluster.syncFromLeader("n3", "n5", discovery3.NewEpoch)
	requireOperations(t, planN5Round3, zab.SNAP)
	if planN5Round3.Instructions[0].Snapshot == nil || planN5Round3.Instructions[0].Snapshot.LastZXID != zxid(2, 2) {
		t.Fatalf("n5 SNAP plan = %+v", planN5Round3.Instructions[0])
	}
	assertClusterLogsEqual(t, cluster, "n1", "n3", "n4", "n5")

	cluster.broadcast("n3", "metadata:/epoch3/gamma=G")
	cluster.broadcast("n3", "metadata:/epoch3/delta=D")
	assertClusterLogsEqual(t, cluster, "n1", "n3", "n4", "n5")

	// Crashed round-2 leader n2 rejoins with its uncommitted epoch-2 tail and
	// needs TRUNC followed by the epoch-3 DIFF.
	cluster.startFollower("n2", 3)
	planN2Rejoin := cluster.syncFromLeader("n3", "n2", discovery3.NewEpoch)
	requireOperations(t, planN2Rejoin, zab.TRUNC, zab.DIFF)
	if planN2Rejoin.Instructions[0].Boundary != zxid(2, 2) {
		t.Fatalf("n2 rejoin trunc boundary = %s", planN2Rejoin.Instructions[0].Boundary)
	}
	n2Diff := planN2Rejoin.Instructions[1].Entries
	if len(n2Diff) != 2 || n2Diff[0].ZXID != zxid(3, 1) || n2Diff[1].ZXID != zxid(3, 2) {
		t.Fatalf("n2 rejoin DIFF = %+v", n2Diff)
	}
	assertClusterLogsEqual(t, cluster, "n1", "n2", "n3", "n4", "n5")

	// Round 4: n3 crashes and n1 is elected across a quorum of returned nodes.
	cluster.crash("n3")
	discovery4 := completeFailoverDiscovery(t, cluster.size,
		epochMessage(zab.CEPOCH, "n1", 3, zxid(3, 2)),
		epochMessage(zab.ACKEPOCH, "n2", 3, zxid(3, 2)),
		epochMessage(zab.ACKEPOCH, "n4", 3, zxid(3, 2)),
		epochMessage(zab.ACKEPOCH, "n5", 3, zxid(3, 2)),
	)
	if discovery4.NewEpochNumber != 4 || discovery4.NewEpoch != zxid(4, 0) {
		t.Fatalf("round 4 epoch = %s", discovery4.NewEpoch)
	}
	cluster.startLeader("n1", 4)
	cluster.startFollower("n2", 4)
	cluster.startFollower("n4", 4)
	cluster.startFollower("n5", 4)
	cluster.broadcast("n1", "metadata:/epoch4/final=consensus")
	assertClusterLogsEqual(t, cluster, "n1", "n2", "n4", "n5")

	// Old round-3 leader n3 returns and receives only the epoch-4 DIFF.
	cluster.startFollower("n3", 4)
	planN3Rejoin := cluster.syncFromLeader("n1", "n3", discovery4.NewEpoch)
	requireOperations(t, planN3Rejoin, zab.DIFF)
	if len(planN3Rejoin.Instructions[0].Entries) != 1 ||
		!planN3Rejoin.Instructions[0].Entries[0].Equal(testEntry(4, 1, "metadata:/epoch4/final=consensus")) {
		t.Fatalf("n3 rejoin DIFF = %+v", planN3Rejoin.Instructions[0].Entries)
	}
	assertClusterLogsEqual(t, cluster, "n1", "n2", "n3", "n4", "n5")

	// A stale epoch-3 proposal is explicitly rejected by the epoch-4 follower.
	_, err := cluster.node("n3").follower.HandleProposal(
		zab.ProposalMessage{ZXID: zxid(3, 9), Payload: []byte("stale-cross-epoch")},
	)
	if !errors.Is(err, zab.ErrStaleEpoch) {
		t.Fatalf("stale rejoin proposal error = %v, want ErrStaleEpoch", err)
	}

	finalLog := cluster.node("n1").log
	if got := finalLog.CommittedThrough(); got != zxid(4, 1) {
		t.Fatalf("final committed through = %s, want %s", got, zxid(4, 1))
	}
	finalEntries := finalLog.Entries()
	if len(finalEntries) != 8 {
		t.Fatalf("final log length = %d, want 8 (3 epoch-1 + 2 epoch-2 + 2 epoch-3 + 1 epoch-4)", len(finalEntries))
	}
}
