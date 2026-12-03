package epaxos_test

import (
	"reflect"
	"testing"

	epaxos "prescreen.local/ps-df01babca9/epaxos"
)

// TestCrossDCMutualDependencyRingTarjanOrder reproduces two concurrently
// proposed commands in different WAN regions whose merged dependency sets
// form a two-node cycle. The two Fast-Path quorums intersect at dc-a; the
// Tarjan SCC must break the cycle with (Seq, InstanceID) and every replica
// must apply the same total order.
func TestCrossDCMutualDependencyRingTarjanOrder(t *testing.T) {
	ids := []epaxos.NodeID{"dc-a", "dc-b", "dc-c", "dc-d", "dc-e"}
	cluster := epaxos.NewCluster(ids, epaxos.KeySetConflictDetector{})
	stores := cluster.AttachKV()

	sharedKey := epaxos.Key{Namespace: "cross-dc-orders", Name: "ring-42"}
	commandA := epaxos.NewKVCommand("gamma-A", epaxos.KeyValue{Key: sharedKey, Value: "A"})
	commandB := epaxos.NewKVCommand("gamma-B", epaxos.KeyValue{Key: sharedKey, Value: "B"})

	// gamma-A is created at dc-a but its local PreAccept is deferred until
	// gamma-B's PreAccept has reached dc-a and dc-d/dc-e.
	requestA := cluster.MustNode("dc-a").BeginCommand(commandA)
	idA := requestA.Instance
	if want := (epaxos.InstanceID{Leader: "dc-a", Number: 1}); idA != want {
		t.Fatalf("idA = %s, want %s", idA, want)
	}

	// dc-b first observes A. Its leader therefore gives B the initial
	// dependency A and Seq=2.
	responseAatB := cluster.MustNode("dc-b").HandlePreAccept(requestA)
	if !responseAatB.OK {
		t.Fatalf("A PreAccept at dc-b rejected: %s", responseAatB.Reason)
	}
	requestB := cluster.MustNode("dc-b").BeginCommand(commandB)
	idB := requestB.Instance
	if want := (epaxos.InstanceID{Leader: "dc-b", Number: 1}); idB != want {
		t.Fatalf("idB = %s, want %s", idB, want)
	}
	if requestB.Attrs.Seq != 2 || len(requestB.Attrs.Deps) != 1 || requestB.Attrs.Deps[0] != idA {
		t.Fatalf("B initial attrs = %+v, want Seq=2 Deps=[%s]", requestB.Attrs, idA)
	}

	responseBatB := cluster.MustNode("dc-b").HandlePreAccept(requestB)
	if !responseBatB.OK {
		t.Fatalf("B PreAccept at dc-b rejected: %s", responseBatB.Reason)
	}

	// At dc-a, B is recorded before A's local PreAccept is handled. Thus A's
	// local merge adds B and raises A's Seq to 3.
	responseBatA := cluster.MustNode("dc-a").HandlePreAccept(requestB)
	if !responseBatA.OK {
		t.Fatalf("B PreAccept at dc-a rejected: %s", responseBatA.Reason)
	}
	responseAatA := cluster.MustNode("dc-a").HandlePreAccept(requestA)
	if !responseAatA.OK {
		t.Fatalf("A PreAccept at dc-a rejected: %s", responseAatA.Reason)
	}

	// dc-c sees B first and then A, producing the same merged A tuple.
	responseBatC := cluster.MustNode("dc-c").HandlePreAccept(requestB)
	responseAatC := cluster.MustNode("dc-c").HandlePreAccept(requestA)
	if !responseBatC.OK || !responseAatC.OK {
		t.Fatalf("dc-c PreAccept failed: B=%s A=%s", responseBatC.Reason, responseAatC.Reason)
	}

	// dc-d and dc-e are the other two members of A's deterministic Fast
	// quorum {dc-a, dc-d, dc-e}; they also see B before A.
	responseBatD := cluster.MustNode("dc-d").HandlePreAccept(requestB)
	responseAatD := cluster.MustNode("dc-d").HandlePreAccept(requestA)
	responseBatE := cluster.MustNode("dc-e").HandlePreAccept(requestB)
	responseAatE := cluster.MustNode("dc-e").HandlePreAccept(requestA)
	if !responseBatD.OK || !responseAatD.OK || !responseBatE.OK || !responseAatE.OK {
		t.Fatalf("dc-d/dc-e PreAccept failed")
	}

	fastA := epaxos.CheckFastPath(3, epaxos.FastVotesFromPreAccept([]epaxos.PreAcceptResponse{
		responseAatA, responseAatD, responseAatE,
	}))
	wantAAttrs := epaxos.Attributes{Seq: 3, Deps: []epaxos.InstanceID{idB}}
	if !fastA.Fast {
		t.Fatalf("A fast quorum failed: %s", fastA.Reason)
	}
	if !fastA.Attributes.Equal(wantAAttrs) {
		t.Fatalf("A fast attrs = %+v, want %+v", fastA.Attributes, wantAAttrs)
	}

	// B's Fast quorum is {dc-b, dc-a, dc-c}. Its replies retain Seq=2 and
	// dependency A.
	fastB := epaxos.CheckFastPath(3, epaxos.FastVotesFromPreAccept([]epaxos.PreAcceptResponse{
		responseBatB, responseBatA, responseBatC,
	}))
	wantBAttrs := epaxos.Attributes{Seq: 2, Deps: []epaxos.InstanceID{idA}}
	if !fastB.Fast {
		t.Fatalf("B fast quorum failed: %s", fastB.Reason)
	}
	if !fastB.Attributes.Equal(wantBAttrs) {
		t.Fatalf("B fast attrs = %+v, want %+v", fastB.Attributes, wantBAttrs)
	}

	for _, response := range cluster.CommitAll("dc-a", idA, commandA, fastA.Attributes, true, epaxos.Ballot{}) {
		if !response.OK {
			t.Fatalf("commit A at %s failed: %s", response.From, response.Reason)
		}
	}
	for _, response := range cluster.CommitAll("dc-b", idB, commandB, fastB.Attributes, true, epaxos.Ballot{}) {
		if !response.OK {
			t.Fatalf("commit B at %s failed: %s", response.From, response.Reason)
		}
	}

	// The final graph is A -> B and B -> A. Both are one SCC. Increasing
	// (Seq, InstanceID) orders B(seq=2) before A(seq=3).
	wantOrder := []epaxos.InstanceID{idB, idA}
	plans, err := cluster.ExecuteAll()
	if err != nil {
		t.Fatalf("ExecuteAll error: %v", err)
	}
	for _, id := range ids {
		plan := plans[id]
		if !reflect.DeepEqual(plan.Order, wantOrder) {
			t.Fatalf("node %s ring order = %v, want %v; SCCs=%+v", id, plan.Order, wantOrder, plan.SCCs)
		}
		if len(plan.SCCs) != 1 || !reflect.DeepEqual(plan.SCCs[0], wantOrder) {
			t.Fatalf("node %s SCCs = %+v, want one cycle %v", id, plan.SCCs, wantOrder)
		}
		store := stores[id]
		if value, ok := store.Get(sharedKey); !ok || value != "A" {
			t.Fatalf("node %s final ring value = %q,%v, want A", id, value, ok)
		}
		if history := store.History(); !reflect.DeepEqual(history, []string{"gamma-B", "gamma-A"}) {
			t.Fatalf("node %s ring history = %v, want [gamma-B gamma-A]", id, history)
		}
	}
}
