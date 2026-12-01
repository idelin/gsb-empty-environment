package quorum

import (
	"bytes"
	"errors"
	"fmt"
	"path/filepath"
	"strings"
	"testing"
)

const testBlock BlockID = "vol-1/blk-42"

func tailTrace(c *Cluster, n int) string {
	lines := c.TraceLines()
	if len(lines) > n {
		lines = lines[len(lines)-n:]
	}
	return strings.Join(lines, "\n")
}

func requireOpOK(t *testing.T, c *Cluster, id uint64) OpResult {
	t.Helper()
	if !c.WaitOp(id, DefaultMaxSteps) {
		t.Fatalf("op %d never completed; steps=%d pending=%d\n%s", id, c.Steps(), c.PendingEvents(), tailTrace(c, 60))
	}
	res, ok := c.Result(id)
	if !ok {
		t.Fatalf("op %d missing result", id)
	}
	if !res.Ok {
		t.Fatalf("op %d failed: %v\n%s", id, res.Err, tailTrace(c, 60))
	}
	return res
}

func assertBlockOnAll(t *testing.T, c *Cluster, block BlockID, wantEpoch uint64, wantData string) {
	t.Helper()
	for _, id := range c.NodeIDs() {
		rec, ok := c.Store(id).Get(block)
		if !ok {
			t.Fatalf("replica %s has no record for %s (promised=%d)", id, block, c.Store(id).PromiseEpoch())
		}
		if rec.Epoch != wantEpoch || string(rec.Data) != wantData {
			t.Fatalf("replica %s block %s = (epoch=%d seq=%d data=%q), want epoch=%d data=%q",
				id, block, rec.Epoch, rec.Seq, rec.Data, wantEpoch, wantData)
		}
	}
}

func fenceLatestOf(t *testing.T, res OpResult) uint64 {
	t.Helper()
	fence, ok := IsFenceError(res.Err)
	if !ok {
		t.Fatalf("expected FenceError, got Ok=%v err=%v", res.Ok, res.Err)
	}
	return fence.LatestEpoch
}

// TestClusterHappyPath_3And5 exercises basic quorum write/read and
// convergence on both supported group sizes.
func TestClusterHappyPath_3And5(t *testing.T) {
	for _, n := range []int{3, 5} {
		t.Run(fmt.Sprintf("N=%d", n), func(t *testing.T) {
			c := NewCluster(n, FaultPolicy{})
			if err := c.BootstrapLeader("n0", 1); err != nil {
				t.Fatal(err)
			}
			res := requireOpOK(t, c, c.SubmitWrite("n0", testBlock, []byte("hello-block")))
			if res.Version != (Version{Epoch: 1, Seq: 1}) {
				t.Fatalf("first write version = %s want e1.s1", res.Version)
			}
			c.RunIdle(DefaultMaxSteps)
			assertBlockOnAll(t, c, testBlock, 1, "hello-block")

			readRes := requireOpOK(t, c, c.SubmitRead("n0", testBlock))
			if string(readRes.Data) != "hello-block" || readRes.Repaired {
				t.Fatalf("read = %q repaired=%v", readRes.Data, readRes.Repaired)
			}

			h := ClusterHistory(c, testBlock)
			witness, err := CheckRegister(h)
			if err != nil {
				t.Fatalf("history not linearizable: %v\nwitness=%v", err, witness)
			}
		})
	}
}

// TestPrepareRecoverySelectsHighestCollected seeds divergent versions and
// uses deterministic link latency so the highest (epoch,seq) entry is
// collected by the Prepare majority; recovery must propagate it before the
// new leader opens writes.
func TestPrepareRecoverySelectsHighestCollected(t *testing.T) {
	for _, n := range []int{3, 5} {
		t.Run(fmt.Sprintf("N=%d", n), func(t *testing.T) {
			c := NewCluster(n, FaultPolicy{
				LinkDelay: func(a, b NodeID) (int64, int64, bool) {
					if (a == "n2" && b == "n0") || (a == "n0" && b == "n2") {
						return 100, 100, true
					}
					return 0, 0, false
				},
			})
			block := BlockID("vol/recovery-highest")
			if err := c.Store("n2").Put(NewRecord(block, Version{1, 3}, []byte("v3-candidate"))); err != nil {
				t.Fatal(err)
			}
			if err := c.Store("n0").Put(NewRecord(block, Version{1, 5}, []byte("v5-n0"))); err != nil {
				t.Fatal(err)
			}
			if err := c.Store("n1").Put(NewRecord(block, Version{1, 9}, []byte("v9-highest"))); err != nil {
				t.Fatal(err)
			}
			if n == 5 {
				if err := c.Store("n3").Put(NewRecord(block, Version{1, 7}, []byte("v7-n3"))); err != nil {
					t.Fatal(err)
				}
			}

			if err := c.Failover("n2", 2); err != nil {
				t.Fatal(err)
			}
			// Writes must not open until Prepare recovery finishes: a client
			// write submitted while the candidate is recovering is rejected.
			earlyID := c.SubmitWrite("n2", block, []byte("too-early"))
			if earlyRes, ok := c.Result(earlyID); !ok || earlyRes.Ok {
				t.Fatalf("write during recovery should be rejected: ok=%v res=%+v", ok, earlyRes)
			} else if !errors.Is(earlyRes.Err, ErrNotLeader) && !errors.Is(earlyRes.Err, ErrNotReady) {
				t.Fatalf("early write error = %v, want ErrNotLeader/ErrNotReady", earlyRes.Err)
			}
			if !c.WaitPrepare(2, DefaultMaxSteps) {
				t.Fatalf("Prepare stuck: %v\n%s", c.PrepareErr(2), tailTrace(c, 80))
			}
			if err := c.PrepareErr(2); err != nil {
				t.Fatalf("Prepare failed: %v", err)
			}
			if !c.LeaderReady("n2") {
				t.Fatal("candidate n2 not ready after recovery")
			}
			// Drain delayed-link events, including the late Prepare/Append.
			c.RunIdle(DefaultMaxSteps)

			for _, id := range c.NodeIDs() {
				rec, ok := c.Store(id).Get(block)
				if !ok || rec.Ver() != (Version{Epoch: 1, Seq: 9}) || string(rec.Data) != "v9-highest" {
					t.Fatalf("node %s recovered %+v ok=%v, want (e1.s9, v9-highest)", id, rec, ok)
				}
				if c.Store(id).PromiseEpoch() != 2 {
					t.Fatalf("node %s promised_epoch=%d want 2", id, c.Store(id).PromiseEpoch())
				}
			}

			writeRes := c.Write("n2", block, []byte("new-epoch-write"))
			if !writeRes.Ok || writeRes.Version.Epoch != 2 {
				t.Fatalf("post-recovery write = %+v", writeRes)
			}
			c.RunIdle(DefaultMaxSteps)
			assertBlockOnAll(t, c, block, 2, "new-epoch-write")
		})
	}
}

// TestPrepareRecoversPendingWriteAndFencesOldRetry builds an old leader
// whose write only exists locally (all its replication attempts are
// script-dropped). The new leader's Prepare collects that pending set from
// the old leader and recovers it to a majority; once the fault script is
// removed, the old leader's delayed epoch-1 retry is fenced with epoch 2.
func TestPrepareRecoversPendingWriteAndFencesOldRetry(t *testing.T) {
	for _, n := range []int{3, 5} {
		t.Run(fmt.Sprintf("N=%d", n), func(t *testing.T) {
			block := BlockID("vol/pending-recover")
			dropOldAttempts := func(p *Packet) bool {
				return p.Req != nil &&
					p.Req.Kind == KindAppend &&
					p.Req.From == "n0" &&
					p.Req.Epoch == 1 &&
					p.Req.Record != nil &&
					string(p.Req.Record.Data) == "pending-write"
			}
			c := NewCluster(n, FaultPolicy{Seed: 11, DropIf: dropOldAttempts})
			if err := c.BootstrapLeader("n0", 1); err != nil {
				t.Fatal(err)
			}

			oldID := c.SubmitWrite("n0", block, []byte("pending-write"))
			c.RunIdle(40) // let initial attempts and retries happen (all dropped)

			if err := c.Failover("n2", 2); err != nil {
				t.Fatal(err)
			}
			if !c.WaitPrepare(2, DefaultMaxSteps) {
				t.Fatalf("Prepare stuck: %v\n%s", c.PrepareErr(2), tailTrace(c, 100))
			}
			if err := c.PrepareErr(2); err != nil {
				t.Fatalf("Prepare failed: %v\n%s", err, tailTrace(c, 100))
			}
			if !c.LeaderReady("n2") {
				t.Fatal("n2 not ready")
			}
			// Restore a perfect network: the old leader's stale retry now reaches
			// replicas that promised epoch 2 and must be fenced.
			c.SetPolicy(FaultPolicy{Seed: 11})
			if !c.WaitOp(oldID, DefaultMaxSteps) {
				t.Fatalf("old op did not terminate\n%s", tailTrace(c, 80))
			}
			oldRes, _ := c.Result(oldID)
			if oldRes.Ok {
				t.Fatalf("stale old-master write unexpectedly committed: %+v", oldRes)
			}
			if latest := fenceLatestOf(t, oldRes); latest != 2 {
				t.Fatalf("fence latest epoch = %d want 2", latest)
			}
			c.RunIdle(DefaultMaxSteps)

			// The pending entry collected via Prepare is now majority-replicated
			// with its original (epoch, seq) version preserved.
			assertBlockOnAll(t, c, block, 1, "pending-write")

			// Strong read after recovery returns the reconciled pending value.
			readRes := c.Read("n2", block)
			if !readRes.Ok || string(readRes.Data) != "pending-write" || readRes.Version != (Version{Epoch: 1, Seq: 1}) {
				t.Fatalf("post-recovery read = %+v", readRes)
			}

			// New writes are accepted only after recovery completed.
			newRes := c.Write("n2", block, []byte("after-recovery-write"))
			if !newRes.Ok || newRes.Version.Epoch != 2 {
				t.Fatalf("new write after recovery = %+v", newRes)
			}
			c.RunIdle(DefaultMaxSteps)
			assertBlockOnAll(t, c, block, 2, "after-recovery-write")

			// Majority replicas recorded explicit fence rejects for epoch 1.
			fenceRejects := 0
			for _, id := range c.NodeIDs() {
				for _, ev := range c.Node(id).Events() {
					if ev.Type == "fence-reject" && ev.Epoch == 1 {
						fenceRejects++
					}
				}
			}
			if fenceRejects == 0 {
				t.Fatal("no fence-reject events observed for stale epoch 1")
			}
		})
	}
}

// TestReadRepairDivergence injects lagging replicas by dropping the initial
// write's Append to them, then parks the healthy read replies so the read
// quorum contains divergent versions. The read must repair the highest
// version back to laggards and return that version (never stale).
func TestReadRepairDivergence(t *testing.T) {
	for _, n := range []int{3, 5} {
		t.Run(fmt.Sprintf("N=%d", n), func(t *testing.T) {
			block := BlockID("vol/read-repair")
			stale := map[NodeID]bool{}
			healthy := map[NodeID]bool{}
			if n == 3 {
				stale["n2"] = true
				healthy["n1"] = true
			} else {
				stale["n3"] = true
				stale["n4"] = true
				healthy["n1"] = true
				healthy["n2"] = true
			}

			writePolicy := FaultPolicy{
				Seed: 5,
				DropIf: func(p *Packet) bool {
					return p.Req != nil &&
						p.Req.Kind == KindAppend &&
						p.Req.Record != nil &&
						string(p.Req.Record.Data) == "repair-value" &&
						stale[p.To]
				},
			}
			c := NewCluster(n, writePolicy)
			if err := c.BootstrapLeader("n0", 1); err != nil {
				t.Fatal(err)
			}
			wres := c.Write("n0", block, []byte("repair-value"))
			if !wres.Ok {
				t.Fatalf("initial write failed: %v", wres.Err)
			}
			c.RunIdle(DefaultMaxSteps)
			for id := range stale {
				if _, ok := c.Store(id).Get(block); ok {
					t.Fatalf("script setup failed: stale replica %s already has block", id)
				}
			}

			// Park read replies from healthy replicas so the first quorum set
			// includes the lagging (empty) replicas.
			repairReadPolicy := FaultPolicy{
				Seed: 5,
				HoldIf: func(p *Packet) bool {
					return p.Resp != nil && p.Resp.Kind == KindRead && healthy[p.Resp.From]
				},
			}
			c.SetPolicy(repairReadPolicy)
			rid := c.SubmitRead("n0", block)
			rres := requireOpOK(t, c, rid)
			if !rres.Repaired {
				t.Fatalf("divergent quorum read did not perform repair: %+v", rres)
			}
			if string(rres.Data) != "repair-value" || rres.Version.Seq != 1 {
				t.Fatalf("repair read returned stale/wrong value: %+v", rres)
			}

			// Release parked replies and drain all repair traffic.
			if released := c.ReleaseHeld(); released == 0 {
				t.Fatal("expected parked healthy read replies")
			}
			c.RunIdle(DefaultMaxSteps)
			for id := range stale {
				rec, ok := c.Store(id).Get(block)
				if !ok || string(rec.Data) != "repair-value" {
					t.Fatalf("lagging replica %s not repaired: %+v ok=%v", id, rec, ok)
				}
			}

			// A subsequent quorum read sees agreement and needs no repair.
			c.SetPolicy(FaultPolicy{Seed: 5})
			r2 := c.Read("n0", block)
			if !r2.Ok || r2.Repaired || string(r2.Data) != "repair-value" {
				t.Fatalf("post-repair read = %+v", r2)
			}
		})
	}
}

// TestDualMasterConcurrentWrites is the headline split-brain scenario:
// after partitioning the original leader, a new leader runs Prepare at
// epoch 2 on the majority and serves concurrent writes; the old leader's
// delayed epoch-1 write is fenced with the latest epoch. The successful
// history must be linearizable.
func TestDualMasterConcurrentWrites(t *testing.T) {
	for _, n := range []int{3, 5} {
		t.Run(fmt.Sprintf("N=%d", n), func(t *testing.T) {
			c := NewCluster(n, FaultPolicy{Seed: 21})
			oldLeader := NodeID("n0")
			newLeader := NodeID("n1")
			if err := c.BootstrapLeader(oldLeader, 1); err != nil {
				t.Fatal(err)
			}

			initID := c.SubmitWrite(oldLeader, testBlock, []byte("init-v0"))
			requireOpOK(t, c, initID)
			c.RunIdle(DefaultMaxSteps)
			assertBlockOnAll(t, c, testBlock, 1, "init-v0")

			// Split brain: isolate the old leader from the majority side.
			c.PartitionIsolate(oldLeader)

			// Old master still accepts and attempts a write with epoch 1.
			oldID := c.SubmitWrite(oldLeader, testBlock, []byte("old-stale"))
			c.RunIdle(24) // a few retry rounds under the partition

			// New master wins the majority and runs Prepare(epoch=2).
			if err := c.Failover(newLeader, 2); err != nil {
				t.Fatal(err)
			}
			if !c.WaitPrepare(2, DefaultMaxSteps) {
				t.Fatalf("new leader Prepare stuck: %v\n%s", c.PrepareErr(2), tailTrace(c, 100))
			}
			if err := c.PrepareErr(2); err != nil {
				t.Fatalf("Prepare failed: %v", err)
			}
			if !c.LeaderReady(newLeader) {
				t.Fatal("new leader not ready")
			}

			// Heal the partition before the new master's writes fan out so the
			// old leader rejoins and adopts epoch 2 via the new replication
			// traffic; its own delayed epoch-1 retries remain in flight and
			// will be fenced when they reach the majority.
			c.Heal()

			// Concurrent writes and a read on the new master, all in flight
			// before the event loop pumps them.
			newW1 := c.SubmitWrite(newLeader, testBlock, []byte("new-v1"))
			newW2 := c.SubmitWrite(newLeader, testBlock, []byte("new-v2"))
			readID := c.SubmitRead(newLeader, testBlock)
			if !c.WaitOps([]uint64{oldID, newW1, newW2, readID}, DefaultMaxSteps) {
				for _, id := range []uint64{oldID, newW1, newW2, readID} {
					res, ok := c.Result(id)
					t.Logf("op %d result ok=%v err=%v", id, ok, res.Err)
				}
				t.Fatalf("concurrent ops did not all finish; steps=%d pending=%d\n%s",
					c.Steps(), c.PendingEvents(), tailTrace(c, 120))
			}
			c.RunIdle(DefaultMaxSteps)

			oldRes, _ := c.Result(oldID)
			if oldRes.Ok {
				t.Fatalf("old master write committed despite fence: %+v", oldRes)
			}
			if latest := fenceLatestOf(t, oldRes); latest != 2 {
				t.Fatalf("old master fence latest=%d want 2", latest)
			}

			w1 := requireOpOK(t, c, newW1)
			w2 := requireOpOK(t, c, newW2)
			readRes := requireOpOK(t, c, readID)
			if w1.Version.Epoch != 2 || w2.Version.Epoch != 2 || w2.Version.Seq <= w1.Version.Seq {
				t.Fatalf("new write versions wrong: w1=%s w2=%s", w1.Version, w2.Version)
			}
			if string(readRes.Data) != "new-v2" {
				t.Fatalf("concurrent read returned %q, want new-v2 (repair may have occurred=%v)",
					readRes.Data, readRes.Repaired)
			}

			// Every replica converges to the highest new-master version.
			assertBlockOnAll(t, c, testBlock, 2, "new-v2")
			for _, id := range c.NodeIDs() {
				if got := c.Store(id).PromiseEpoch(); got != 2 {
					t.Fatalf("node %s promised_epoch=%d want 2", id, got)
				}
			}

			// The successful history is linearizable.
			h := ClusterHistory(c, testBlock)
			witness, err := CheckRegister(h)
			if err != nil {
				t.Fatalf("dual-master history not linearizable: %v\nwitness=%s\ntrace:\n%s",
					err, FormatWitness(h, witness), tailTrace(c, 120))
			}
			t.Logf("N=%d linearization: %s", n, FormatWitness(h, witness))

			// The old leader itself recorded the fence and stepped down.
			oldNode := c.Node(oldLeader)
			if oldNode.Role() != RoleFollower || oldNode.Epoch() != 2 {
				t.Fatalf("old leader role=%s epoch=%d, want follower/epoch2", oldNode.Role(), oldNode.Epoch())
			}
		})
	}
}

// TestReplicaRestartAndFailover verifies durable state survives a replica
// restart and that restarting the leader triggers a working Prepare.
func TestReplicaRestartAndFailover(t *testing.T) {
	c := NewCluster(3, FaultPolicy{Seed: 3})
	block := BlockID("vol/restart")
	if err := c.BootstrapLeader("n0", 1); err != nil {
		t.Fatal(err)
	}
	requireOpOK(t, c, c.SubmitWrite("n0", block, []byte("before-restart")))
	c.RunIdle(DefaultMaxSteps)

	c.Restart("n2") // follower restart keeps its durable store
	if c.Node("n2").PromisedEpoch() != 1 {
		t.Fatalf("restarted follower lost promised_epoch: %d", c.Node("n2").PromisedEpoch())
	}
	if rec, ok := c.Store("n2").Get(block); !ok || string(rec.Data) != "before-restart" {
		t.Fatalf("restarted follower lost record: %+v ok=%v", rec, ok)
	}
	w := c.Write("n0", block, []byte("after-follower-restart"))
	if !w.Ok {
		t.Fatalf("write after follower restart failed: %v", w.Err)
	}
	c.RunIdle(DefaultMaxSteps)
	assertBlockOnAll(t, c, block, 1, "after-follower-restart")

	// Restart the leader; its volatile leadership is gone but disk state
	// (promised_epoch + records) remains.
	c.Restart("n0")
	if c.Node("n0").Role() != RoleFollower || c.Node("n0").Ready() {
		t.Fatalf("restarted leader should be follower/not ready: role=%s ready=%v",
			c.Node("n0").Role(), c.Node("n0").Ready())
	}
	if err := c.Failover("n1", 2); err != nil {
		t.Fatal(err)
	}
	if !c.WaitPrepare(2, DefaultMaxSteps) || c.PrepareErr(2) != nil {
		t.Fatalf("failover after leader restart failed: %v\n%s", c.PrepareErr(2), tailTrace(c, 80))
	}
	if !c.LeaderReady("n1") {
		t.Fatal("n1 not ready")
	}
	readRes := c.Read("n1", block)
	if !readRes.Ok || string(readRes.Data) != "after-follower-restart" {
		t.Fatalf("read after restart failover = %+v", readRes)
	}
	newWrite := c.Write("n1", block, []byte("post-restart-failover"))
	if !newWrite.Ok || newWrite.Version.Epoch != 2 {
		t.Fatalf("write after restart failover = %+v", newWrite)
	}
	c.RunIdle(DefaultMaxSteps)
	assertBlockOnAll(t, c, block, 2, "post-restart-failover")
}

// TestFileStoreClusterReopen models a full process restart: file-backed
// stores are reopened and a fresh Cluster recovers via Prepare.
func TestFileStoreClusterReopen(t *testing.T) {
	dir := t.TempDir()
	ids := []NodeID{"n0", "n1", "n2"}
	openStores := func() map[NodeID]Store {
		stores := make(map[NodeID]Store, len(ids))
		for _, id := range ids {
			st, err := OpenFileStore(filepath.Join(dir, string(id)+".state"))
			if err != nil {
				t.Fatalf("open store %s: %v", id, err)
			}
			stores[id] = st
		}
		return stores
	}
	block := BlockID("vol/file-backed")

	c := NewClusterWithStores(DefaultConfig(3), FaultPolicy{Seed: 13}, openStores())
	if err := c.BootstrapLeader("n0", 1); err != nil {
		t.Fatal(err)
	}
	if w := c.Write("n0", block, []byte("file-durable-value")); !w.Ok {
		t.Fatalf("write failed: %v", w.Err)
	}
	c.RunIdle(DefaultMaxSteps)
	for _, st := range c.stores {
		_ = st.Close()
	}

	c2 := NewClusterWithStores(DefaultConfig(3), FaultPolicy{Seed: 13}, openStores())
	if c2.Node("n0").PromisedEpoch() != 1 {
		t.Fatalf("promised_epoch did not survive process restart: %d", c2.Node("n0").PromisedEpoch())
	}
	if err := c2.Failover("n1", 2); err != nil {
		t.Fatal(err)
	}
	if !c2.WaitPrepare(2, DefaultMaxSteps) || c2.PrepareErr(2) != nil {
		t.Fatalf("Prepare after reopen failed: %v\n%s", c2.PrepareErr(2), tailTrace(c2, 80))
	}
	rr := c2.Read("n1", block)
	if !rr.Ok || string(rr.Data) != "file-durable-value" {
		t.Fatalf("durable read after reopen = %+v", rr)
	}
	w := c2.Write("n1", block, []byte("after-reopen-write"))
	if !w.Ok || w.Version.Epoch != 2 {
		t.Fatalf("write after reopen = %+v", w)
	}
	c2.RunIdle(DefaultMaxSteps)
	assertBlockOnAll(t, c2, block, 2, "after-reopen-write")
}

// TestDeterministicFaultSoak runs a fixed-seed mix of loss, latency,
// reordering, partitions and restarts with concurrent operations, then
// verifies linearizability of every block history and final convergence.
func TestDeterministicFaultSoak(t *testing.T) {
	for _, n := range []int{3, 5} {
		t.Run(fmt.Sprintf("N=%d", n), func(t *testing.T) {
			c := NewCluster(n, FaultPolicy{
				Seed:       20261202,
				MinDelay:   1,
				MaxDelay:   6,
				DropChance: 0.08,
			})
			if err := c.BootstrapLeader("n0", 1); err != nil {
				t.Fatal(err)
			}
			blockA := BlockID("vol/soak-a")
			blockB := BlockID("vol/soak-b")
			payload := 0

			for round := 0; round < 4; round++ {
				switch round {
				case 1:
					c.PartitionIsolate(NodeID(fmt.Sprintf("n%d", n-1)))
				case 2:
					c.Restart("n2")
				case 3:
					c.PartitionIsolate("n1")
				}

				var ids []uint64
				for k := 0; k < 3; k++ {
					payload++
					ids = append(ids, c.SubmitWrite("n0", blockA, []byte(fmt.Sprintf("a-r%d-k%d-%d", round, k, payload))))
					payload++
					ids = append(ids, c.SubmitWrite("n0", blockB, []byte(fmt.Sprintf("b-r%d-k%d-%d", round, k, payload))))
				}
				ids = append(ids, c.SubmitRead("n0", blockA))
				ids = append(ids, c.SubmitRead("n0", blockB))

				if !c.WaitOps(ids, DefaultMaxSteps) {
					t.Fatalf("round %d ops stalled steps=%d pending=%d\n%s",
						round, c.Steps(), c.PendingEvents(), tailTrace(c, 120))
				}
				for _, id := range ids {
					op := c.Op(id)
					if !op.Ok {
						t.Fatalf("round %d op %d (%s %s) failed: %s", round, id, op.Kind, op.Block, op.Err)
					}
				}
				if round == 1 || round == 3 {
					c.Heal()
				}
				c.RunIdle(20000)
			}

			converge := func(block BlockID) {
				t.Helper()
				for attempt := 0; attempt < 15; attempt++ {
					r := c.Read("n0", block)
					c.RunIdle(20000)
					if !r.Ok {
						continue
					}
					recs := c.BlockRecords(block)
					same := true
					for _, id := range c.NodeIDs() {
						rec := recs[id]
						if rec == nil || rec.Ver() != r.Version || !bytes.Equal(rec.Data, r.Data) {
							same = false
						}
					}
					if same {
						return
					}
				}
				t.Fatalf("block %s did not converge after repair rounds", block)
			}
			converge(blockA)
			converge(blockB)

			for _, block := range []BlockID{blockA, blockB} {
				h := ClusterHistory(c, block)
				witness, err := CheckRegister(h)
				if err != nil {
					t.Fatalf("soak history for %s not linearizable: %v\nwitness=%s\ntrace tail:\n%s",
						block, err, FormatWitness(h, witness), tailTrace(c, 120))
				}
				t.Logf("soak N=%d block=%s ops=%d linearizable via %s", n, block, len(h.Ops), FormatWitness(h, witness))
			}
		})
	}
}

// TestSimulationDeterministicReplay runs the dual-master script twice with
// the same seed and compares a canonical state snapshot.
func TestSimulationDeterministicReplay(t *testing.T) {
	snapshot := func() string {
		c := buildDualMasterScenario(t, 3, 20260101)
		var b strings.Builder
		for _, id := range c.NodeIDs() {
			fmt.Fprintf(&b, "%s promise=%d role=%s\n", id, c.Store(id).PromiseEpoch(), c.Node(id).Role())
			for _, rec := range c.Store(id).All() {
				fmt.Fprintf(&b, "  %s %s crc=%08x data=%q\n", rec.Block, rec.Ver(), rec.CRC32C, rec.Data)
			}
		}
		return b.String()
	}
	first := snapshot()
	second := snapshot()
	if first != second {
		t.Fatalf("deterministic replay mismatch:\n--- first ---\n%s\n--- second ---\n%s", first, second)
	}
}

// buildDualMasterScenario is the shared script used by the replay test.
func buildDualMasterScenario(t *testing.T, n int, seed int64) *Cluster {
	t.Helper()
	c := NewCluster(n, FaultPolicy{Seed: seed})
	block := BlockID("vol/replay")
	if err := c.BootstrapLeader("n0", 1); err != nil {
		t.Fatal(err)
	}
	requireOpOK(t, c, c.SubmitWrite("n0", block, []byte("init")))
	c.RunIdle(DefaultMaxSteps)
	c.PartitionIsolate("n0")
	oldID := c.SubmitWrite("n0", block, []byte("old"))
	c.RunIdle(12)
	if err := c.Failover("n1", 2); err != nil {
		t.Fatal(err)
	}
	if !c.WaitPrepare(2, DefaultMaxSteps) || c.PrepareErr(2) != nil {
		t.Fatalf("prepare failed: %v", c.PrepareErr(2))
	}
	c.Heal()
	w1 := c.SubmitWrite("n1", block, []byte("new1"))
	w2 := c.SubmitWrite("n1", block, []byte("new2"))
	if !c.WaitOps([]uint64{oldID, w1, w2}, DefaultMaxSteps) {
		t.Fatal("replay scenario ops stalled")
	}
	c.RunIdle(DefaultMaxSteps)
	return c
}

// TestLeaderLeaseExpiry verifies the time-bounded lease fence: after the
// leader lease elapses, the leader refuses new writes locally; a fresh
// Prepare at a higher epoch grants a new lease and restores service.
func TestLeaderLeaseExpiry(t *testing.T) {
	cfg := DefaultConfig(3)
	cfg.LeaseTTL = 1000
	c := NewClusterWithStores(cfg, FaultPolicy{}, map[NodeID]Store{
		"n0": NewMemoryStore(), "n1": NewMemoryStore(), "n2": NewMemoryStore(),
	})
	if err := c.BootstrapLeader("n0", 1); err != nil {
		t.Fatal(err)
	}
	if w := c.Write("n0", testBlock, []byte("before-lease")); !w.Ok {
		t.Fatalf("write before lease expiry failed: %v", w.Err)
	}
	c.RunIdle(DefaultMaxSteps)

	c.AdvanceClock(cfg.LeaseTTL + 1)
	id := c.SubmitWrite("n0", testBlock, []byte("after-lease-expired"))
	res, ok := c.Result(id)
	if !ok {
		t.Fatal("lease-expired write produced no result")
	}
	if res.Ok || !errors.Is(res.Err, ErrLeaseExpired) {
		t.Fatalf("expected ErrLeaseExpired, got ok=%v err=%v", res.Ok, res.Err)
	}
	if c.Node("n0").Role() != RoleFollower {
		t.Fatalf("expired leader should step down, role=%s", c.Node("n0").Role())
	}

	if err := c.Failover("n1", 2); err != nil {
		t.Fatal(err)
	}
	if !c.WaitPrepare(2, DefaultMaxSteps) || c.PrepareErr(2) != nil {
		t.Fatalf("failover after lease expiry failed: %v", c.PrepareErr(2))
	}
	w := c.Write("n1", testBlock, []byte("lease-renewed-write"))
	if !w.Ok || w.Version.Epoch != 2 {
		t.Fatalf("write under new lease failed: %+v", w)
	}
	c.RunIdle(DefaultMaxSteps)
	assertBlockOnAll(t, c, testBlock, 2, "lease-renewed-write")
}
