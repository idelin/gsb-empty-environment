package epaxos_test

import (
	"reflect"
	"testing"

	epaxos "prescreen.local/ps-df01babca9/epaxos"
)

func TestClusterSlowPathMergesPartialConflictAndConverges(t *testing.T) {
	ids := []epaxos.NodeID{"dc-a", "dc-b", "dc-c"}
	cluster := epaxos.NewCluster(ids, epaxos.KeySetConflictDetector{})
	stores := cluster.AttachKV()

	sharedKey := epaxos.Key{Namespace: "slow-path", Name: "same-key"}
	seedCommand := epaxos.NewKVCommand("seed-command", epaxos.KeyValue{Key: sharedKey, Value: "seed"})
	targetCommand := epaxos.NewKVCommand("slow-target", epaxos.KeyValue{Key: sharedKey, Value: "target"})

	// Only dc-b has already observed the conflicting seed instance. This makes
	// the deterministic Fast quorum {dc-a, dc-b} return different attrs.
	seedRequest := cluster.MustNode("dc-b").BeginCommand(seedCommand)
	seedID := seedRequest.Instance
	seedResponse := cluster.MustNode("dc-b").HandlePreAccept(seedRequest)
	if !seedResponse.OK {
		t.Fatalf("seed PreAccept failed: %s", seedResponse.Reason)
	}

	outcome, err := cluster.Submit("dc-a", targetCommand)
	if err != nil {
		t.Fatalf("Submit target error: %v", err)
	}
	if outcome.Fast {
		t.Fatal("partial local conflict must prevent Fast-Path agreement")
	}
	if outcome.FastResult.Reason == "" {
		t.Fatal("expected a Fast-Path disagreement reason")
	}
	if outcome.Accept == nil || !outcome.Accept.Committed {
		t.Fatalf("slow Accept did not reach quorum: %+v", outcome.Accept)
	}
	if !outcome.Committed {
		t.Fatal("merged Slow Path command was not committed")
	}
	wantMerged := epaxos.Attributes{Seq: 2, Deps: []epaxos.InstanceID{seedID}}
	if !outcome.Merged.Equal(wantMerged) {
		t.Fatalf("merged attrs = %+v, want %+v", outcome.Merged, wantMerged)
	}

	for _, id := range cluster.IDs() {
		record, ok := cluster.MustNode(id).Record(outcome.Instance)
		if !ok || record.Phase != epaxos.PhaseCommitted {
			t.Fatalf("node %s target record ok=%v phase=%s", id, ok, record.Phase)
		}
		if !record.Attrs.Equal(wantMerged) {
			t.Fatalf("node %s target attrs = %+v", id, record.Attrs)
		}
	}

	// Propagate the previously local seed so the complete dependency graph is
	// present on every replica before deterministic execution.
	seedCommits := cluster.CommitAll(
		"dc-b", seedID, seedCommand, seedResponse.Attrs, false,
		epaxos.Ballot{Term: 1, Leader: "dc-b"},
	)
	for _, response := range seedCommits {
		if !response.OK {
			t.Fatalf("seed Commit at %s failed: %s", response.From, response.Reason)
		}
	}

	wantOrder := []epaxos.InstanceID{seedID, outcome.Instance}
	assertSameExecutionState(t, cluster, stores, wantOrder)
	for id, store := range stores {
		if value, ok := store.Get(sharedKey); !ok || value != "target" {
			t.Fatalf("node %s final value = %q,%v, want target", id, value, ok)
		}
		if history := store.History(); !reflect.DeepEqual(history, []string{"seed-command", "slow-target"}) {
			t.Fatalf("node %s history = %v", id, history)
		}
	}
}
