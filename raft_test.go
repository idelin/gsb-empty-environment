package raft

import (
	"bytes"
	"sort"
	"testing"
)

type acceptanceCluster struct {
	t         *testing.T
	nodes     map[NodeID]*Node
	order     []NodeID
	drop      func(Message) bool
	applied   map[NodeID][]Entry
	reads     map[NodeID][]ReadState
	snapshots map[NodeID]uint64
}

func newAcceptanceCluster(t *testing.T, voters, learners []NodeID, mutate ...func(*Config)) *acceptanceCluster {
	t.Helper()
	c := &acceptanceCluster{
		t:         t,
		nodes:     make(map[NodeID]*Node),
		applied:   make(map[NodeID][]Entry),
		reads:     make(map[NodeID][]ReadState),
		snapshots: make(map[NodeID]uint64),
	}
	ids := append([]NodeID(nil), voters...)
	ids = append(ids, learners...)
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	for _, id := range ids {
		cfg := Config{
			ID:            id,
			Peers:         append([]NodeID(nil), voters...),
			Learners:      append([]NodeID(nil), learners...),
			ElectionTick:  10,
			HeartbeatTick: 1,
			PreVote:       true,
			CheckQuorum:   true,
			RandSeed:      int64(id)*7919 + 17,
		}
		for _, fn := range mutate {
			fn(&cfg)
		}
		c.nodes[id] = NewNode(cfg)
		c.order = append(c.order, id)
	}
	return c
}

func (c *acceptanceCluster) deliver() {
	c.t.Helper()
	for iter := 0; iter < 20000; iter++ {
		activity := false
		for _, id := range c.order {
			n := c.nodes[id]
			rd := n.Ready()
			if len(rd.ReadStates) > 0 {
				c.reads[id] = append(c.reads[id], rd.ReadStates...)
				activity = true
			}
			if rd.Snapshot != nil {
				c.snapshots[id] = rd.Snapshot.Index
				activity = true
			}
			if len(rd.CommittedEntries) > 0 {
				c.applied[id] = append(c.applied[id], rd.CommittedEntries...)
				activity = true
			}
			if len(rd.Messages) > 0 || rd.Snapshot != nil {
				activity = true
			}
			n.Advance(rd)
			for _, m := range rd.Messages {
				if c.drop != nil && c.drop(m) {
					continue
				}
				to := c.nodes[m.To]
				if to == nil {
					continue
				}
				if err := to.Step(m); err != nil {
					c.t.Fatalf("step %s from %d to %d: %v", m.Type, m.From, m.To, err)
				}
			}
		}
		if !activity {
			return
		}
	}
	c.t.Fatal("cluster did not quiesce")
}

func (c *acceptanceCluster) tickAll(ticks int) {
	c.t.Helper()
	for i := 0; i < ticks; i++ {
		for _, id := range c.order {
			c.nodes[id].Tick()
		}
		c.deliver()
	}
}

func (c *acceptanceCluster) tickIDs(ids []NodeID, ticks int) {
	c.t.Helper()
	for i := 0; i < ticks; i++ {
		for _, id := range ids {
			c.nodes[id].Tick()
		}
		c.deliver()
	}
}

func (c *acceptanceCluster) elect(id NodeID) {
	c.t.Helper()
	if err := c.nodes[id].Step(Message{Type: MsgHup, To: id}); err != nil {
		c.t.Fatalf("hup node %d: %v", id, err)
	}
	c.deliver()
	if !c.nodes[id].IsLeader() {
		c.t.Fatalf("node %d not leader; states=%v", id, c.states())
	}
}

func (c *acceptanceCluster) states() map[NodeID]string {
	out := make(map[NodeID]string)
	for id, n := range c.nodes {
		out[id] = n.State().String()
	}
	return out
}

func (c *acceptanceCluster) partition(a, b map[NodeID]bool) {
	c.drop = func(m Message) bool {
		return (a[m.From] && b[m.To]) || (b[m.From] && a[m.To])
	}
}

func (c *acceptanceCluster) noDrop() { c.drop = nil }

func (c *acceptanceCluster) expireLease(ids []NodeID, ticks int) {
	for i := 0; i < ticks; i++ {
		for _, id := range ids {
			n := c.nodes[id]
			n.Tick()
			// Suppress this node's own campaign while advancing its clock.
			n.electionElapsed = 0
		}
	}
}

func acceptanceSet(ids ...NodeID) map[NodeID]bool {
	out := make(map[NodeID]bool, len(ids))
	for _, id := range ids {
		out[id] = true
	}
	return out
}

func (c *acceptanceCluster) leaderIn(ids ...NodeID) NodeID {
	for _, id := range ids {
		if n := c.nodes[id]; n != nil && n.IsLeader() {
			return id
		}
	}
	return None
}

func (c *acceptanceCluster) hasApplied(id NodeID, data []byte) bool {
	for _, e := range c.applied[id] {
		if e.Type == EntryNormal && bytes.Equal(e.Data, data) {
			return true
		}
	}
	return false
}

func (c *acceptanceCluster) latestConfigEntry(id NodeID) (Entry, bool) {
	n := c.nodes[id]
	for i := n.log.lastIndex(); i > n.log.snapshot.Index; i-- {
		e, ok := n.log.entryAt(i)
		if !ok {
			break
		}
		if e.Type == EntryConfChange {
			return e, true
		}
	}
	return Entry{}, false
}

func TestRaftAcceptanceElectionAndLogReplication(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3}, nil)
	c.elect(1)
	if got, want := c.nodes[1].Term(), uint64(1); got != want {
		t.Fatalf("term=%d want %d", got, want)
	}

	idx, err := c.nodes[1].Propose([]byte("alpha"))
	if err != nil {
		t.Fatal(err)
	}
	c.deliver()
	for _, id := range []NodeID{1, 2, 3} {
		if c.nodes[id].CommitIndex() < idx {
			t.Fatalf("node %d commit=%d want >=%d", id, c.nodes[id].CommitIndex(), idx)
		}
		if !c.hasApplied(id, []byte("alpha")) {
			t.Fatalf("node %d did not apply alpha", id)
		}
	}
}

func TestRaftAcceptanceLeaderOnlyCommitsOldTermEntriesIndirectly(t *testing.T) {
	// Construct a leader whose log contains uncommitted entries from old
	// terms, then verify that replication alone never commits them. Only a
	// current-term entry reaching a quorum commits the old prefix indirectly.
	n := NewNode(Config{
		ID:            1,
		Peers:         []NodeID{1, 2, 3},
		ElectionTick:  10,
		HeartbeatTick: 1,
	})
	n.state = StateLeader
	n.term = 3
	n.vote = 1
	n.log.append(
		Entry{Term: 1, Type: EntryNormal},
		Entry{Term: 2, Type: EntryNormal},
	)
	n.progress[2] = &progress{matchIndex: 2, nextIndex: 3}
	n.progress[3] = &progress{matchIndex: 2, nextIndex: 3}
	n.maybeCommit()
	if n.commitIndex != 0 {
		t.Fatalf("old-term entries committed directly: commit=%d", n.commitIndex)
	}

	n.log.append(Entry{Term: 3, Type: EntryNoOp})
	n.progress[2].matchIndex = 2
	n.progress[3].matchIndex = 2
	n.maybeCommit()
	if n.commitIndex != 0 {
		t.Fatalf("commit advanced without a current-term quorum: commit=%d", n.commitIndex)
	}
	n.progress[2].matchIndex = 3
	n.maybeCommit()
	if n.commitIndex != 3 {
		t.Fatalf("current-term entry did not commit old prefix: commit=%d want 3", n.commitIndex)
	}
}

func TestRaftAcceptanceSingleNodeLeaderCommitsNoOp(t *testing.T) {
	n := NewNode(Config{
		ID:            1,
		Peers:         []NodeID{1},
		ElectionTick:  10,
		HeartbeatTick: 1,
		PreVote:       true,
	})
	n.becomeCandidate()
	n.term = 2
	n.becomeLeader()
	if n.CommitIndex() == 0 {
		t.Fatal("single-node leader should commit its NoOp immediately")
	}
}

func TestRaftAcceptanceConfigurationQuorumMath(t *testing.T) {
	joint := JointConfiguration(
		[]NodeID{1, 2, 3},
		[]NodeID{3, 4, 5},
		[]NodeID{6},
	)
	if joint.Quorum(map[NodeID]bool{1: true, 2: true, 3: true}) {
		t.Fatal("old-only quorum accepted for joint configuration")
	}
	if !joint.Quorum(map[NodeID]bool{1: true, 2: true, 4: true, 5: true}) {
		t.Fatal("dual majority rejected")
	}
	if joint.QuorumIndex(map[NodeID]uint64{1: 5, 2: 5, 3: 5, 4: 2, 5: 2}) != 2 {
		t.Fatal("joint quorum index must be the minimum of both sides")
	}
}

func TestRaftAcceptanceJointConfigurationElectionNeedsBothMajorities(t *testing.T) {
	n := NewNode(Config{
		ID:            1,
		Peers:         []NodeID{1, 2, 3},
		Learners:      []NodeID{4},
		ElectionTick:  10,
		HeartbeatTick: 1,
	})
	n.log.append(Entry{
		Term: 1,
		Type: EntryConfChange,
		Data: EncodeConfiguration(JointConfiguration(
			[]NodeID{1, 2, 3},
			[]NodeID{1, 2, 3, 4},
			nil,
		)),
	})
	n.term = 2
	n.state = StateCandidate
	n.vote = 1
	n.campaignTerm = 2
	n.votes = map[NodeID]bool{1: true, 2: true}
	if n.effectiveConfig().Quorum(n.votes) {
		t.Fatal("joint quorum accepted an old-only majority")
	}
	if n.IsLeader() {
		t.Fatal("candidate won with only the old-config majority")
	}
	n.handleVoteResp(Message{Type: MsgVoteResp, From: 3, Term: 2})
	if !n.IsLeader() {
		t.Fatal("candidate did not win after both joint majorities")
	}
}

func TestRaftAcceptanceCheckQuorumMakesIsolatedLeaderStepDown(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3}, nil)
	c.elect(1)
	c.partition(acceptanceSet(1), acceptanceSet(2, 3))
	for i := 0; i < 30 && c.nodes[1].IsLeader(); i++ {
		c.nodes[1].Tick()
		c.deliver()
	}
	if c.nodes[1].IsLeader() {
		t.Fatal("isolated leader did not step down under CheckQuorum")
	}
	if c.nodes[1].State() != StateFollower {
		t.Fatalf("state=%v want follower", c.nodes[1].State())
	}
}

func TestRaftAcceptanceJointConsensusRequiresBothMajorities(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3}, []NodeID{4})
	c.elect(1)

	c.partition(acceptanceSet(1, 2), acceptanceSet(3, 4))
	idx, err := c.nodes[1].ProposeConfChange(ConfChange{Type: ConfChangeAddNode, NodeID: 4})
	if err != nil {
		t.Fatal(err)
	}
	c.deliver()

	if !c.nodes[1].Configuration().IsJoint() {
		t.Fatalf("expected joint configuration, got %+v", c.nodes[1].Configuration())
	}
	if c.nodes[1].CommitIndex() >= idx {
		t.Fatalf("C_old,new committed with only an old-config majority: commit=%d idx=%d",
			c.nodes[1].CommitIndex(), idx)
	}
	if _, err := c.nodes[1].ProposeConfChange(ConfChange{Type: ConfChangeAddNode, NodeID: 5}); err != ErrConfigChangeInProgress {
		t.Fatalf("second config change err=%v want %v", err, ErrConfigChangeInProgress)
	}

	c.noDrop()
	c.tickAll(1)
	cfg := c.nodes[1].Configuration()
	if cfg.IsJoint() || !cfg.IsVoter(4) {
		t.Fatalf("configuration did not finalize: %+v", cfg)
	}
	for _, id := range []NodeID{1, 2, 3, 4} {
		if c.nodes[id].CommitIndex() < idx {
			t.Fatalf("node %d commit=%d want >=%d", id, c.nodes[id].CommitIndex(), idx)
		}
	}
}

func TestRaftAcceptanceUncommittedJointConfigurationIsTruncatedAndRollsBack(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3, 4, 5}, []NodeID{6})
	c.elect(1)

	c.partition(acceptanceSet(1, 2), acceptanceSet(3, 4, 5, 6))
	jointIdx, err := c.nodes[1].ProposeConfChange(ConfChange{Type: ConfChangeAddNode, NodeID: 6})
	if err != nil {
		t.Fatal(err)
	}
	c.deliver()
	if c.nodes[1].CommitIndex() >= jointIdx {
		t.Fatal("joint entry should be uncommitted in the minority partition")
	}

	// Let the majority side's heartbeat leases expire, then elect a new
	// leader that does not contain C_old,new.
	c.expireLease([]NodeID{3, 4, 5}, 30)
	c.elect(3)
	if c.nodes[3].Term() <= c.nodes[1].Term() {
		t.Fatalf("new leader term=%d old leader term=%d", c.nodes[3].Term(), c.nodes[1].Term())
	}

	c.noDrop()
	c.tickAll(3)
	if c.nodes[1].IsLeader() {
		t.Fatal("old leader should have stepped down")
	}
	cfg := c.nodes[1].Configuration()
	if cfg.IsJoint() {
		t.Fatalf("stale joint configuration was not rolled back: %+v", cfg)
	}
	for _, id := range []NodeID{1, 2} {
		if e, ok := c.latestConfigEntry(id); ok {
			if decoded, err := DecodeConfiguration(e.Data); err == nil && decoded.IsJoint() {
				t.Fatalf("node %d still has C_old,new at index %d", id, e.Index)
			}
		}
		if c.nodes[id].CommitIndex() < 2 {
			t.Fatalf("node %d did not catch up: commit=%d", id, c.nodes[id].CommitIndex())
		}
	}
}

func TestRaftAcceptancePreVotePreventsIsolatedNodeFromBumpingTerm(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3}, nil)
	c.elect(1)
	termBefore := c.nodes[1].Term()

	c.partition(acceptanceSet(3), acceptanceSet(1, 2))
	c.tickAll(40)
	if c.nodes[3].Term() != termBefore {
		t.Fatalf("isolated node term=%d want %d", c.nodes[3].Term(), termBefore)
	}
	if c.nodes[3].State() != StatePreCandidate {
		t.Fatalf("isolated node state=%v want pre-candidate", c.nodes[3].State())
	}

	c.noDrop()
	if err := c.nodes[3].Step(Message{Type: MsgHup, To: 3}); err != nil {
		t.Fatal(err)
	}
	c.deliver()
	if c.nodes[3].Term() != termBefore {
		t.Fatalf("reconnected node term=%d want %d", c.nodes[3].Term(), termBefore)
	}
	for _, id := range []NodeID{1, 2, 3} {
		if c.nodes[id].Term() != termBefore {
			t.Fatalf("node %d term changed to %d", id, c.nodes[id].Term())
		}
	}
	if !c.nodes[1].IsLeader() {
		t.Fatal("leader was displaced by a rejected PreVote")
	}
}

func TestRaftAcceptanceReadIndexWaitsForNoOpAndQuorumConfirmation(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3}, nil)
	// Drop replication from the future leader so it can win the vote but
	// cannot commit its NoOp yet.
	c.drop = func(m Message) bool {
		return m.From == 1 && (m.Type == MsgApp || m.Type == MsgHeartbeat)
	}
	c.elect(1)
	if c.nodes[1].CommitIndex() != 0 {
		t.Fatalf("NoOp unexpectedly committed: %d", c.nodes[1].CommitIndex())
	}

	ctx := []byte("read-token")
	if err := c.nodes[1].ReadIndex(ctx); err != nil {
		t.Fatal(err)
	}
	c.deliver()
	if len(c.reads[1]) != 0 {
		t.Fatalf("read released before NoOp commit: %+v", c.reads[1])
	}

	c.noDrop()
	c.tickAll(3)
	if len(c.reads[1]) != 1 {
		t.Fatalf("reads=%+v want exactly one", c.reads[1])
	}
	if !bytes.Equal(c.reads[1][0].RequestCtx, ctx) {
		t.Fatalf("read context=%q want %q", c.reads[1][0].RequestCtx, ctx)
	}
	if c.nodes[1].AppliedIndex() < c.reads[1][0].Index {
		t.Fatalf("read index %d not applied (applied=%d)",
			c.reads[1][0].Index, c.nodes[1].AppliedIndex())
	}
}

func TestRaftAcceptanceReadIndexRequiresBothJointMajorities(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3}, []NodeID{4})
	c.elect(1)
	c.partition(acceptanceSet(1, 2), acceptanceSet(3, 4))
	if _, err := c.nodes[1].ProposeConfChange(ConfChange{Type: ConfChangeAddNode, NodeID: 4}); err != nil {
		t.Fatal(err)
	}
	c.deliver()
	if !c.nodes[1].Configuration().IsJoint() {
		t.Fatal("expected joint configuration")
	}

	ctx := []byte("joint-read")
	if err := c.nodes[1].ReadIndex(ctx); err != nil {
		t.Fatal(err)
	}
	c.deliver()
	if len(c.reads[1]) != 0 {
		t.Fatalf("read released with only one side of the joint quorum: %+v", c.reads[1])
	}

	c.noDrop()
	c.tickAll(4)
	if len(c.reads[1]) != 1 {
		t.Fatalf("joint read did not release after both majorities: %+v", c.reads[1])
	}
}

func TestRaftAcceptanceOldLeaderStepsDownAfterCommittingSelfRemoval(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3}, nil)
	c.elect(1)

	if _, err := c.nodes[1].ProposeConfChange(ConfChange{Type: ConfChangeRemoveNode, NodeID: 1}); err != nil {
		t.Fatal(err)
	}
	c.deliver()
	c.tickAll(1)

	if c.nodes[1].IsLeader() {
		t.Fatal("removed old leader still leads")
	}
	if c.nodes[1].Lead() != None {
		t.Fatalf("removed old leader still has lead=%d", c.nodes[1].Lead())
	}
	cfg := c.nodes[2].Configuration()
	if cfg.IsJoint() || cfg.IsVoter(1) {
		t.Fatalf("new configuration still contains removed leader: %+v", cfg)
	}
	if c.nodes[2].CommitIndex() < c.nodes[2].LastIndex() {
		t.Fatalf("C_new not committed on follower: commit=%d last=%d",
			c.nodes[2].CommitIndex(), c.nodes[2].LastIndex())
	}
}

func TestRaftAcceptanceLearnerPromotion(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3}, []NodeID{4})
	c.elect(1)
	if c.nodes[1].Configuration().IsVoter(4) {
		t.Fatal("learner is unexpectedly a voter")
	}

	if _, err := c.nodes[1].ProposeConfChange(ConfChange{Type: ConfChangePromoteLearner, NodeID: 4}); err != nil {
		t.Fatal(err)
	}
	c.deliver()
	cfg := c.nodes[1].Configuration()
	if cfg.IsJoint() || !cfg.IsVoter(4) || cfg.IsLearner(4) {
		t.Fatalf("learner promotion failed: %+v", cfg)
	}
	for _, id := range []NodeID{1, 2, 3, 4} {
		if c.nodes[id].CommitIndex() < c.nodes[1].CommitIndex() {
			t.Fatalf("node %d did not commit promotion", id)
		}
	}
}

func TestRaftAcceptanceInstallSnapshotPreservesJointConfiguration(t *testing.T) {
	c := newAcceptanceCluster(t, []NodeID{1, 2, 3}, []NodeID{4})
	c.elect(1)

	dropCNew := func(m Message) bool {
		for _, e := range m.Entries {
			if e.Type != EntryConfChange {
				continue
			}
			if cfg, err := DecodeConfiguration(e.Data); err == nil && !cfg.IsJoint() {
				return true
			}
		}
		return false
	}
	c.partition(acceptanceSet(1, 2), acceptanceSet(3, 4))
	baseDrop := c.drop
	c.drop = func(m Message) bool {
		return baseDrop(m) || (m.From == 1 && dropCNew(m))
	}

	if _, err := c.nodes[1].ProposeConfChange(ConfChange{Type: ConfChangeRemoveNode, NodeID: 3}); err != nil {
		t.Fatal(err)
	}
	c.deliver()
	if !c.nodes[1].CommittedConfiguration().IsJoint() {
		t.Fatalf("committed config=%+v want joint", c.nodes[1].CommittedConfiguration())
	}
	if c.nodes[1].Configuration().IsJoint() {
		t.Fatal("C_new should be the effective uncommitted configuration")
	}
	if err := c.nodes[1].CreateSnapshot(c.nodes[1].CommitIndex(), []byte("state")); err != nil {
		t.Fatal(err)
	}

	// Connect only the lagging learner. The leader must fall back to an
	// InstallSnapshot, whose embedded configuration is the joint config.
	c.partition(acceptanceSet(1, 4), acceptanceSet(2, 3))
	baseDrop = c.drop
	c.drop = func(m Message) bool {
		return baseDrop(m) || (m.From == 1 && dropCNew(m))
	}
	c.tickAll(2)
	if c.snapshots[4] == 0 {
		t.Fatalf("learner did not install a snapshot; states=%v", c.states())
	}
	cfg := c.nodes[4].Configuration()
	if !cfg.IsJoint() {
		t.Fatalf("snapshot lost joint configuration: %+v", cfg)
	}
	if !containsID(cfg.NewVoters, 2) || containsID(cfg.NewVoters, 3) {
		t.Fatalf("snapshot installed wrong joint sides: %+v", cfg)
	}
}
