package quorum

import (
	"fmt"
	"math/rand"
	"testing"
)

// TestDeterministicMultiSeedStress runs many fixed seeds across 3 and 5
// replicas. Each round injects a deterministic fault mode, runs a concurrent
// write/read batch against the current leader, converges reads with repair,
// then performs a Prepare-based leader switch at the next epoch. Every
// successful history must remain linearizable.
func TestDeterministicMultiSeedStress(t *testing.T) {
	for seed := int64(1); seed <= 12; seed++ {
		for _, n := range []int{3, 5} {
			t.Run(fmt.Sprintf("seed=%d/N=%d", seed, n), func(t *testing.T) {
				driver := rand.New(rand.NewSource(seed*7919 + int64(n)))
				policy := FaultPolicy{
					Seed:       seed*100 + int64(n),
					MinDelay:   int64(driver.Intn(3)),
					MaxDelay:   int64(3 + driver.Intn(5)),
					DropChance: 0.03 + driver.Float64()*0.08,
				}
				c := NewCluster(n, policy)
				block := BlockID(fmt.Sprintf("vol/stress-%d-%d", seed, n))

				leader := NodeID("n0")
				if err := c.BootstrapLeader(leader, 1); err != nil {
					t.Fatal(err)
				}
				currentEpoch := uint64(1)
				nextLeaderIndex := 1

				otherNodes := func(exclude NodeID) []NodeID {
					var out []NodeID
					for _, id := range c.NodeIDs() {
						if id != exclude {
							out = append(out, id)
						}
					}
					return out
				}

				for round := 0; round < 4; round++ {
					mode := driver.Intn(4)
					switch mode {
					case 1:
						victims := otherNodes(leader)
						c.PartitionIsolate(victims[driver.Intn(len(victims))])
					case 2:
						victims := otherNodes(leader)
						c.Restart(victims[driver.Intn(len(victims))])
					}

					writeCount := 2 + driver.Intn(3)
					var ids []uint64
					for k := 0; k < writeCount; k++ {
						payload := fmt.Sprintf("s%d-r%d-w%d", seed, round, k)
						ids = append(ids, c.SubmitWrite(leader, block, []byte(payload)))
					}
					ids = append(ids, c.SubmitRead(leader, block))

					if !c.WaitOps(ids, DefaultMaxSteps) {
						t.Fatalf("seed=%d N=%d round=%d ops stalled steps=%d pending=%d\n%s",
							seed, n, round, c.Steps(), c.PendingEvents(), tailTrace(c, 80))
					}
					for _, id := range ids {
						op := c.Op(id)
						if !op.Ok {
							t.Fatalf("seed=%d N=%d round=%d op %d (%s) failed: %s",
								seed, n, round, id, op.Kind, op.Err)
						}
					}
					c.Heal()
					c.RunIdle(10000)

					// Converge all replicas via quorum read repair.
					converged := false
					for attempt := 0; attempt < 12; attempt++ {
						r := c.Read(leader, block)
						c.RunIdle(10000)
						if !r.Ok {
							continue
						}
						recs := c.BlockRecords(block)
						same := true
						for _, id := range c.NodeIDs() {
							rec := recs[id]
							if rec == nil || rec.Ver() != r.Version {
								same = false
								break
							}
						}
						if same {
							converged = true
							break
						}
					}
					if !converged {
						t.Fatalf("seed=%d N=%d round=%d block did not converge", seed, n, round)
					}

					// Leader switch at the next monotonic epoch.
					currentEpoch++
					newLeader := NodeID(fmt.Sprintf("n%d", nextLeaderIndex))
					nextLeaderIndex = (nextLeaderIndex + 1) % n
					if newLeader == leader {
						newLeader = NodeID(fmt.Sprintf("n%d", (nextLeaderIndex+1)%n))
					}
					if err := c.Failover(newLeader, currentEpoch); err != nil {
						t.Fatalf("failover %s epoch %d: %v", newLeader, currentEpoch, err)
					}
					if !c.WaitPrepare(currentEpoch, DefaultMaxSteps) || c.PrepareErr(currentEpoch) != nil {
						t.Fatalf("seed=%d N=%d round=%d Prepare(%d) failed: %v\n%s",
							seed, n, round, currentEpoch, c.PrepareErr(currentEpoch), tailTrace(c, 80))
					}
					if !c.LeaderReady(newLeader) {
						t.Fatalf("seed=%d N=%d new leader %s not ready", seed, n, newLeader)
					}
					leader = newLeader
					c.RunIdle(10000)
				}

				h := ClusterHistory(c, block)
				witness, err := CheckRegister(h)
				if err != nil {
					t.Fatalf("seed=%d N=%d history not linearizable: %v\nwitness=%s",
						seed, n, err, FormatWitness(h, witness))
				}
				for _, id := range c.NodeIDs() {
					if p := c.Store(id).PromiseEpoch(); p > currentEpoch {
						t.Fatalf("seed=%d N=%d node %s promised epoch %d beyond current %d",
							seed, n, id, p, currentEpoch)
					}
				}
				t.Logf("seed=%d N=%d ok: %d ops linearizable, final leader=%s epoch=%d",
					seed, n, len(h.Ops), leader, currentEpoch)
			})
		}
	}
}
