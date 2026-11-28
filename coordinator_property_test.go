package kip848

import (
	"fmt"
	"math/rand"
	"testing"
	"time"
)

func TestRandomizedMembershipConvergesWithoutDoubleOwnership(t *testing.T) {
	for _, strategy := range []Strategy{Uniform, Range} {
		for seed := int64(0); seed < 20; seed++ {
			t.Run(fmt.Sprintf("%s/%d", strategy, seed), func(t *testing.T) {
				random := rand.New(rand.NewSource(seed*100 + int64(len(strategy))))
				coordinator, _ := newHarness(t, strategy, map[string]int{
					"alpha": 3,
					"beta":  5,
				})
				topics := []string{"alpha", "beta"}
				nextMember := 0
				active := make([]string, 0)

				for step := 0; step < 35; step++ {
					switch choice := random.Intn(10); {
					case choice < 3 || len(active) == 0:
						id := fmt.Sprintf("m%d", nextMember)
						nextMember++
						joinMember(t, coordinator, JoinRequest{
							MemberID:       id,
							Topics:         topics,
							SessionTimeout: time.Hour,
						})
						active = append(active, id)
					case choice < 6:
						id := active[random.Intn(len(active))]
						snapshot, ok := coordinator.Member(id)
						if !ok || snapshot.Fenced {
							continue
						}
						heartbeat(t, coordinator, HeartbeatRequest{
							MemberID:        id,
							MemberEpoch:     snapshot.MemberEpoch,
							OwnedPartitions: snapshot.CurrentAssignment.Subtract(snapshot.PartitionsPendingRevocation),
						})
					case choice < 7:
						if len(active) > 1 {
							index := random.Intn(len(active))
							id := active[index]
							if err := coordinator.Leave(id); err != nil {
								t.Fatalf("leave %s: %v", id, err)
							}
							active = append(active[:index], active[index+1:]...)
						}
					default:
						id := active[random.Intn(len(active))]
						snapshot, ok := coordinator.Member(id)
						if !ok || snapshot.Fenced || snapshot.CurrentAssignment.Len() == 0 {
							continue
						}
						tp := snapshot.CurrentAssignment.Sorted()[0]
						response, err := coordinator.OffsetCommit(OffsetCommitRequest{
							MemberID:    id,
							MemberEpoch: snapshot.MemberEpoch,
							Offsets:     map[TopicPartition]int64{tp: int64(step)},
						})
						if err != nil || response.ErrorCode != ErrorNone {
							t.Fatalf("commit %s/%s: code=%s err=%v", id, tp, response.ErrorCode, err)
						}
					}
					requireInvariant(t, coordinator)
				}

				// Every active member must be able to converge using only
				// heartbeats; no join or leave is needed to break a cycle.
				for round := 0; round < 12; round++ {
					for _, id := range active {
						snapshot, ok := coordinator.Member(id)
						if !ok || snapshot.Fenced {
							continue
						}
						heartbeat(t, coordinator, HeartbeatRequest{
							MemberID:        id,
							MemberEpoch:     snapshot.MemberEpoch,
							OwnedPartitions: snapshot.CurrentAssignment.Subtract(snapshot.PartitionsPendingRevocation),
						})
					}
				}

				snapshot := coordinator.Snapshot()
				assigned := make(map[TopicPartition]string)
				loads := make([]int, 0)
				for _, member := range snapshot.Members {
					if member.Fenced {
						continue
					}
					if member.State != STABLE {
						t.Fatalf("member %s still %s after heartbeat rounds: held=%s target=%s pendingRev=%s",
							member.MemberID, member.State, member.CurrentAssignment,
							member.TargetAssignment, member.PartitionsPendingRevocation)
					}
					loads = append(loads, member.CurrentAssignment.Len())
					for _, tp := range member.CurrentAssignment.Sorted() {
						if previous, exists := assigned[tp]; exists {
							t.Fatalf("partition %s held by %s and %s", tp, previous, member.MemberID)
						}
						assigned[tp] = member.MemberID
					}
				}
				if len(active) > 0 && len(assigned) != 8 {
					t.Fatalf("converged assignment covers %d partitions, want 8", len(assigned))
				}
				if len(loads) > 1 {
					minLoad, maxLoad := loads[0], loads[0]
					for _, load := range loads {
						if load < minLoad {
							minLoad = load
						}
						if load > maxLoad {
							maxLoad = load
						}
					}
					if maxLoad-minLoad > 1 {
						t.Fatalf("loads %v are not balanced", loads)
					}
				}
			})
		}
	}
}
