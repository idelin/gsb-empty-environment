package epaxos_test

import (
	"fmt"
	"reflect"
	"testing"

	epaxos "prescreen.local/ps-df01babca9/epaxos"
)

func assertSameExecutionState(
	t *testing.T,
	cluster *epaxos.Cluster,
	stores map[epaxos.NodeID]*epaxos.KVStore,
	wantOrder []epaxos.InstanceID,
) {
	t.Helper()
	plans, err := cluster.ExecuteAll()
	if err != nil {
		t.Fatalf("ExecuteAll error: %v", err)
	}

	var baseOrder []epaxos.InstanceID
	var baseSnapshot map[epaxos.Key]string
	var baseHistory []string
	for _, id := range cluster.IDs() {
		plan := plans[id]
		if plan == nil {
			t.Fatalf("missing plan for %s", id)
		}
		if wantOrder != nil && !reflect.DeepEqual(plan.Order, wantOrder) {
			t.Fatalf("node %s order = %v, want %v", id, plan.Order, wantOrder)
		}
		store := stores[id]
		if store == nil {
			t.Fatalf("missing KV store for %s", id)
		}
		snapshot := store.Snapshot()
		history := store.History()
		if baseOrder == nil {
			baseOrder = plan.Order
			baseSnapshot = snapshot
			baseHistory = history
			continue
		}
		if !reflect.DeepEqual(plan.Order, baseOrder) {
			t.Fatalf("node %s order %v differs from base %v", id, plan.Order, baseOrder)
		}
		if !reflect.DeepEqual(snapshot, baseSnapshot) {
			t.Fatalf("node %s snapshot %#v differs from base %#v", id, snapshot, baseSnapshot)
		}
		if !reflect.DeepEqual(history, baseHistory) {
			t.Fatalf("node %s history %v differs from base %v", id, history, baseHistory)
		}
	}
}

func TestClusterFastPathN3AndN5(t *testing.T) {
	for _, n := range []int{3, 5} {
		t.Run(fmt.Sprintf("N=%d", n), func(t *testing.T) {
			ids := make([]epaxos.NodeID, n)
			for i := range ids {
				ids[i] = epaxos.NodeID(fmt.Sprintf("dc-%c", 'a'+i))
			}
			cluster := epaxos.NewCluster(ids, nil)
			stores := cluster.AttachKV()

			key := epaxos.Key{Namespace: "control-plane", Name: fmt.Sprintf("fast-key-%d", n)}
			command := epaxos.NewKVCommand(
				fmt.Sprintf("fast-command-%d", n),
				epaxos.KeyValue{Key: key, Value: fmt.Sprintf("fast-value-%d", n)},
			)

			outcome, err := cluster.Submit(ids[0], command)
			if err != nil {
				t.Fatalf("Submit error: %v", err)
			}
			wantQuorum, err := epaxos.FastQuorumSize(n)
			if err != nil {
				t.Fatal(err)
			}
			if !outcome.Fast {
				t.Fatalf("expected Fast Path, reason=%s, result=%+v", outcome.FastResult.Reason, outcome.FastResult)
			}
			if outcome.Quorum != wantQuorum {
				t.Fatalf("fast quorum = %d, want %d", outcome.Quorum, wantQuorum)
			}
			if !outcome.Committed {
				t.Fatalf("command not committed: %+v", outcome)
			}

			for _, id := range cluster.IDs() {
				record, ok := cluster.MustNode(id).Record(outcome.Instance)
				if !ok {
					t.Fatalf("node %s missing instance %s", id, outcome.Instance)
				}
				if record.Phase != epaxos.PhaseCommitted || !record.FastPath {
					t.Fatalf("node %s record phase=%s fast=%v", id, record.Phase, record.FastPath)
				}
				if !record.Attrs.Equal(outcome.Merged) {
					t.Fatalf("node %s attrs %+v differ from committed %+v", id, record.Attrs, outcome.Merged)
				}
			}

			assertSameExecutionState(t, cluster, stores, []epaxos.InstanceID{outcome.Instance})
			for id, store := range stores {
				if value, ok := store.Get(key); !ok || value != fmt.Sprintf("fast-value-%d", n) {
					t.Fatalf("node %s key %s = %q,%v", id, key, value, ok)
				}
			}
		})
	}
}

func TestClusterSequentialConflictingCommandsFormDependencyOrder(t *testing.T) {
	ids := []epaxos.NodeID{"dc-a", "dc-b", "dc-c"}
	cluster := epaxos.NewCluster(ids, epaxos.KeySetConflictDetector{})
	stores := cluster.AttachKV()

	key := epaxos.Key{Namespace: "storage", Name: "counter"}
	first := epaxos.NewKVCommand("cmd-first", epaxos.KeyValue{Key: key, Value: "1"})
	second := epaxos.NewKVCommand("cmd-second", epaxos.KeyValue{Key: key, Value: "2"})

	firstOutcome, err := cluster.Submit("dc-a", first)
	if err != nil {
		t.Fatalf("first Submit: %v", err)
	}
	if !firstOutcome.Fast || !firstOutcome.Committed {
		t.Fatalf("first command did not fast commit: fast=%v committed=%v reason=%s",
			firstOutcome.Fast, firstOutcome.Committed, firstOutcome.FastResult.Reason)
	}

	secondOutcome, err := cluster.Submit("dc-b", second)
	if err != nil {
		t.Fatalf("second Submit: %v", err)
	}
	if !secondOutcome.Fast || !secondOutcome.Committed {
		t.Fatalf("conflicting second command did not fast commit: fast=%v committed=%v reason=%s accept=%+v",
			secondOutcome.Fast, secondOutcome.Committed, secondOutcome.FastResult.Reason, secondOutcome.Accept)
	}
	if secondOutcome.Merged.Seq != 2 {
		t.Fatalf("second seq = %d, want 2", secondOutcome.Merged.Seq)
	}
	if len(secondOutcome.Merged.Deps) != 1 || secondOutcome.Merged.Deps[0] != firstOutcome.Instance {
		t.Fatalf("second deps = %v, want [%s]", secondOutcome.Merged.Deps, firstOutcome.Instance)
	}

	wantOrder := []epaxos.InstanceID{firstOutcome.Instance, secondOutcome.Instance}
	assertSameExecutionState(t, cluster, stores, wantOrder)
	for id, store := range stores {
		if value, _ := store.Get(key); value != "2" {
			t.Fatalf("node %s final value = %q, want 2", id, value)
		}
		if history := store.History(); !reflect.DeepEqual(history, []string{"cmd-first", "cmd-second"}) {
			t.Fatalf("node %s history = %v", id, history)
		}
	}
}
