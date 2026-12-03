package epaxos_test

import (
	"errors"
	"reflect"
	"testing"

	epaxos "prescreen.local/ps-df01babca9/epaxos"
)

func recoveryReply(node string, record *epaxos.InstanceView, ok bool) epaxos.PrepareResponse {
	return epaxos.PrepareResponse{
		From:     epaxos.NodeID(node),
		OK:       ok,
		Record:   record,
		Promised: epaxos.Ballot{Term: 2, Leader: "recovery"},
	}
}

func TestAdjudicateRecoveryCommittedFastPathWins(t *testing.T) {
	instance := epaxos.InstanceID{Leader: "old-a", Number: 7}
	fastAttrs := epaxos.Attributes{
		Seq:  9,
		Deps: []epaxos.InstanceID{{Leader: "dc-c", Number: 3}},
	}
	command := epaxos.NewKVCommand("fast-committed", epaxos.KeyValue{
		Key:   epaxos.Key{Namespace: "recovery", Name: "fast"},
		Value: "immutable",
	})

	replies := []epaxos.PrepareResponse{
		recoveryReply("n1", &epaxos.InstanceView{
			ID: instance, Command: command, Attrs: fastAttrs,
			Phase: epaxos.PhaseCommitted, FastPath: true,
		}, true),
		recoveryReply("n2", &epaxos.InstanceView{
			ID: instance, Command: command,
			Attrs:  epaxos.Attributes{Seq: 1, Deps: []epaxos.InstanceID{{Leader: "rogue", Number: 1}}},
			Phase:  epaxos.PhaseAccepted,
			Ballot: epaxos.Ballot{Term: 3, Leader: "rogue"},
		}, true),
		recoveryReply("n3", &epaxos.InstanceView{
			ID: instance, Command: command,
			Attrs: epaxos.Attributes{Seq: 2},
			Phase: epaxos.PhasePreAccepted,
		}, true),
		recoveryReply("n4", nil, true),
		recoveryReply("n5", nil, true),
	}

	decision, err := epaxos.AdjudicateRecovery(3, replies)
	if err != nil {
		t.Fatalf("AdjudicateRecovery error: %v", err)
	}
	if decision.Kind != epaxos.RecoveryCommitted {
		t.Fatalf("kind = %s, want Committed", decision.Kind)
	}
	if !decision.Fast {
		t.Fatal("Fast-Path committed record must be marked fast")
	}
	if !decision.Attrs.Equal(fastAttrs) {
		t.Fatalf("decision attrs = %+v, want %+v", decision.Attrs, fastAttrs)
	}
	if decision.Command == nil || decision.Command.ID != command.ID {
		t.Fatalf("decision command = %#v", decision.Command)
	}
	if !reflect.DeepEqual(decision.Sources, []epaxos.NodeID{"n1"}) {
		t.Fatalf("sources = %v, want [n1]", decision.Sources)
	}
}

func TestAdjudicateRecoveryAcceptedUsesHighestBallot(t *testing.T) {
	instance := epaxos.InstanceID{Leader: "old-a", Number: 2}
	command := epaxos.NewKVCommand("accepted")
	oldAttrs := epaxos.Attributes{Seq: 1, Deps: []epaxos.InstanceID{{Leader: "x", Number: 1}}}
	newAttrs := epaxos.Attributes{Seq: 5, Deps: []epaxos.InstanceID{{Leader: "y", Number: 2}}}

	replies := []epaxos.PrepareResponse{
		recoveryReply("n1", &epaxos.InstanceView{
			ID: instance, Command: command, Attrs: oldAttrs, Phase: epaxos.PhaseAccepted,
			Ballot: epaxos.Ballot{Term: 1, Leader: "leader-a"},
		}, true),
		recoveryReply("n2", &epaxos.InstanceView{
			ID: instance, Command: command, Attrs: newAttrs, Phase: epaxos.PhaseAccepted,
			Ballot: epaxos.Ballot{Term: 4, Leader: "leader-b"},
		}, true),
		recoveryReply("n3", &epaxos.InstanceView{
			ID: instance, Command: command, Attrs: epaxos.Attributes{Seq: 2},
			Phase: epaxos.PhasePreAccepted,
		}, true),
		recoveryReply("n4", nil, true),
		recoveryReply("n5", nil, true),
	}

	decision, err := epaxos.AdjudicateRecovery(3, replies)
	if err != nil {
		t.Fatal(err)
	}
	if decision.Kind != epaxos.RecoveryAccepted {
		t.Fatalf("kind = %s, want Accepted", decision.Kind)
	}
	if decision.Ballot.Term != 4 || decision.Ballot.Leader != "leader-b" {
		t.Fatalf("selected ballot = %+v", decision.Ballot)
	}
	if !decision.Attrs.Equal(newAttrs) {
		t.Fatalf("attrs = %+v, want %+v", decision.Attrs, newAttrs)
	}
}

func TestAdjudicateRecoveryMergesPreAcceptedAttributes(t *testing.T) {
	instance := epaxos.InstanceID{Leader: "old-a", Number: 3}
	command := epaxos.NewKVCommand("preaccepted")
	idX := epaxos.InstanceID{Leader: "dc-x", Number: 1}
	idY := epaxos.InstanceID{Leader: "dc-y", Number: 1}
	idZ := epaxos.InstanceID{Leader: "dc-z", Number: 1}

	replies := []epaxos.PrepareResponse{
		recoveryReply("n1", &epaxos.InstanceView{
			ID: instance, Command: command, Phase: epaxos.PhasePreAccepted,
			Attrs: epaxos.Attributes{Seq: 2, Deps: []epaxos.InstanceID{idX}},
		}, true),
		recoveryReply("n2", &epaxos.InstanceView{
			ID: instance, Command: command, Phase: epaxos.PhasePreAccepted,
			Attrs: epaxos.Attributes{Seq: 4, Deps: []epaxos.InstanceID{idY, idX}},
		}, true),
		recoveryReply("n3", &epaxos.InstanceView{
			ID: instance, Command: command, Phase: epaxos.PhasePreAccepted,
			Attrs: epaxos.Attributes{Seq: 3, Deps: []epaxos.InstanceID{idZ}},
		}, true),
		recoveryReply("n4", nil, true),
		recoveryReply("n5", nil, true),
	}

	decision, err := epaxos.AdjudicateRecovery(3, replies)
	if err != nil {
		t.Fatal(err)
	}
	if decision.Kind != epaxos.RecoveryPreAccepted {
		t.Fatalf("kind = %s, want PreAcceptedMerged", decision.Kind)
	}
	wantAttrs := epaxos.Attributes{Seq: 4, Deps: []epaxos.InstanceID{idX, idY, idZ}}
	if !decision.Attrs.Equal(wantAttrs) {
		t.Fatalf("merged attrs = %+v, want %+v", decision.Attrs, wantAttrs)
	}
	if len(decision.Groups) != 3 {
		t.Fatalf("attribute groups = %d, want 3: %+v", len(decision.Groups), decision.Groups)
	}
}

func TestAdjudicateRecoveryRejectsMissingQuorum(t *testing.T) {
	replies := []epaxos.PrepareResponse{
		recoveryReply("n1", nil, true),
		recoveryReply("n2", nil, true),
		recoveryReply("n3", nil, false),
	}
	decision, err := epaxos.AdjudicateRecovery(3, replies)
	if !errors.Is(err, epaxos.ErrNoRecoveryQuorum) {
		t.Fatalf("err = %v, want ErrNoRecoveryQuorum", err)
	}
	if decision.Kind != epaxos.RecoveryNoQuorum {
		t.Fatalf("kind = %s, want NoQuorum", decision.Kind)
	}
}

func TestBallotPreemptionAndCommittedImmutability(t *testing.T) {
	node := epaxos.NewNode(epaxos.NodeConfig{ID: "takeover", N: 3})
	instance := epaxos.InstanceID{Leader: "old-a", Number: 1}
	command := epaxos.NewKVCommand("ballot-command", epaxos.KeyValue{
		Key:   epaxos.Key{Namespace: "ballot", Name: "k"},
		Value: "v",
	})
	attrs := epaxos.Attributes{Seq: 1}

	preAccept := node.HandlePreAccept(epaxos.PreAcceptRequest{
		From: "old-a", Instance: instance, Command: command, Attrs: attrs,
	})
	if !preAccept.OK {
		t.Fatalf("PreAccept failed: %s", preAccept.Reason)
	}

	prepareOne := node.HandlePrepare(epaxos.PrepareRequest{
		From: "new-leader", Instance: instance,
		Ballot: epaxos.Ballot{Term: 1, Leader: "new-leader"},
	})
	if !prepareOne.OK || prepareOne.Promised.Term != 1 {
		t.Fatalf("Prepare term1 = %+v", prepareOne)
	}

	acceptOne := node.HandleAccept(epaxos.AcceptRequest{
		From: "new-leader", Instance: instance,
		Ballot:  epaxos.Ballot{Term: 1, Leader: "new-leader"},
		Command: command, Attrs: attrs,
	})
	if !acceptOne.OK || acceptOne.Phase != epaxos.PhaseAccepted {
		t.Fatalf("Accept term1 = %+v", acceptOne)
	}

	stalePrepare := node.HandlePrepare(epaxos.PrepareRequest{
		From: "old-leader", Instance: instance,
		Ballot: epaxos.Ballot{Term: 0, Leader: "old-leader"},
	})
	if stalePrepare.OK {
		t.Fatal("stale Prepare must be rejected by higher promise")
	}
	staleAccept := node.HandleAccept(epaxos.AcceptRequest{
		From: "old-leader", Instance: instance,
		Ballot:  epaxos.Ballot{Term: 0, Leader: "old-leader"},
		Command: command, Attrs: attrs,
	})
	if staleAccept.OK {
		t.Fatal("stale Accept must be rejected by higher promise")
	}

	prepareTwo := node.HandlePrepare(epaxos.PrepareRequest{
		From: "takeover-two", Instance: instance,
		Ballot: epaxos.Ballot{Term: 2, Leader: "takeover-two"},
	})
	if !prepareTwo.OK || prepareTwo.Record == nil || prepareTwo.Record.Phase != epaxos.PhaseAccepted {
		t.Fatalf("higher Prepare must return Accepted record: %+v", prepareTwo)
	}

	acceptTwo := node.HandleAccept(epaxos.AcceptRequest{
		From: "takeover-two", Instance: instance,
		Ballot:  epaxos.Ballot{Term: 2, Leader: "takeover-two"},
		Command: command, Attrs: epaxos.Attributes{Seq: 2},
	})
	if !acceptTwo.OK {
		t.Fatalf("Accept term2 failed: %s", acceptTwo.Reason)
	}
	record, ok := node.Record(instance)
	if !ok || record.Phase != epaxos.PhaseAccepted || record.Ballot.Term != 2 {
		t.Fatalf("record after preempted Accept = %+v, ok=%v", record, ok)
	}

	commit := node.HandleCommit(epaxos.CommitRequest{
		From: "takeover-two", Instance: instance,
		Ballot:  epaxos.Ballot{Term: 2, Leader: "takeover-two"},
		Command: command, Attrs: epaxos.Attributes{Seq: 2},
	})
	if !commit.OK || commit.Phase != epaxos.PhaseCommitted {
		t.Fatalf("Commit = %+v", commit)
	}

	overwrite := node.HandleAccept(epaxos.AcceptRequest{
		From: "rogue", Instance: instance,
		Ballot:  epaxos.Ballot{Term: 9, Leader: "rogue"},
		Command: epaxos.NewKVCommand("different"),
		Attrs:   epaxos.Attributes{Seq: 99},
	})
	if overwrite.OK {
		t.Fatal("Committed instance must reject a different command even at a higher ballot")
	}
	sameCommit := node.HandleCommit(epaxos.CommitRequest{
		From: "takeover-two", Instance: instance,
		Ballot:  epaxos.Ballot{Term: 2, Leader: "takeover-two"},
		Command: command, Attrs: epaxos.Attributes{Seq: 2},
		Fast: true,
	})
	if !sameCommit.OK {
		t.Fatalf("idempotent same Commit failed: %s", sameCommit.Reason)
	}
}

func TestExplicitPreparePreAcceptedRecoveryConverges(t *testing.T) {
	ids := []epaxos.NodeID{"old-a", "dc-b", "dc-c", "dc-d", "dc-e"}
	cluster := epaxos.NewCluster(ids, nil)
	stores := cluster.AttachKV()

	key := epaxos.Key{Namespace: "recovery", Name: "preaccepted-instance"}
	command := epaxos.NewKVCommand("recover-preaccepted", epaxos.KeyValue{Key: key, Value: "recovered"})
	instance := epaxos.InstanceID{Leader: "old-a", Number: 42}
	request := epaxos.PreAcceptRequest{
		From:     "old-a",
		Instance: instance,
		Command:  command,
		Attrs:    epaxos.Attributes{Seq: 1},
	}

	// Only the failed leader's fast set has durable PreAccepted state.
	for _, id := range []epaxos.NodeID{"old-a", "dc-c", "dc-d"} {
		response := cluster.MustNode(id).HandlePreAccept(request)
		if !response.OK {
			t.Fatalf("PreAccept at %s failed: %s", id, response.Reason)
		}
	}

	outcome, err := cluster.RecoverInstanceWithBallot(
		"dc-b", instance, epaxos.Ballot{Term: 2, Leader: "dc-b"},
	)
	if err != nil {
		t.Fatalf("RecoverInstanceWithBallot error: %v", err)
	}
	if outcome.Decision.Kind != epaxos.RecoveryPreAccepted {
		t.Fatalf("decision = %s, want PreAcceptedMerged", outcome.Decision.Kind)
	}
	if outcome.Accept == nil || !outcome.Accept.Committed {
		t.Fatalf("recovery Accept did not reach quorum: %+v", outcome.Accept)
	}
	if !outcome.Committed {
		t.Fatal("recovery did not commit the merged instance")
	}

	for _, id := range cluster.IDs() {
		record, ok := cluster.MustNode(id).Record(instance)
		if !ok {
			t.Fatalf("node %s missing recovered instance", id)
		}
		if record.Phase != epaxos.PhaseCommitted {
			t.Fatalf("node %s phase = %s", id, record.Phase)
		}
		if !record.Attrs.Equal(outcome.Decision.Attrs) {
			t.Fatalf("node %s attrs %+v != decision %+v", id, record.Attrs, outcome.Decision.Attrs)
		}
	}
	assertSameExecutionState(t, cluster, stores, []epaxos.InstanceID{instance})
	for id, store := range stores {
		if value, ok := store.Get(key); !ok || value != "recovered" {
			t.Fatalf("node %s recovered value = %q,%v", id, value, ok)
		}
		if history := store.History(); !reflect.DeepEqual(history, []string{command.ID}) {
			t.Fatalf("node %s history = %v", id, history)
		}
	}
}

func TestFastCommittedRecoveryIsNeverOverturned(t *testing.T) {
	ids := []epaxos.NodeID{"dc-a", "dc-b", "dc-c", "dc-d", "dc-e"}
	cluster := epaxos.NewCluster(ids, nil)
	stores := cluster.AttachKV()

	key := epaxos.Key{Namespace: "recovery", Name: "fast-committed"}
	command := epaxos.NewKVCommand("fast-after-crash", epaxos.KeyValue{Key: key, Value: "fast-state"})
	submit, err := cluster.Submit("dc-a", command)
	if err != nil {
		t.Fatal(err)
	}
	if !submit.Fast || !submit.Committed {
		t.Fatalf("setup Fast-Path failed: fast=%v committed=%v reason=%s",
			submit.Fast, submit.Committed, submit.FastResult.Reason)
	}

	recovery, err := cluster.RecoverInstance("dc-b", submit.Instance)
	if err != nil {
		t.Fatalf("recovery error: %v", err)
	}
	if recovery.Decision.Kind != epaxos.RecoveryCommitted {
		t.Fatalf("recovery kind = %s, want Committed; reason=%s", recovery.Decision.Kind, recovery.Decision.Reason)
	}
	if !recovery.Decision.Fast {
		t.Fatal("recovery did not recognize Fast-Path commit")
	}
	if recovery.Accept != nil {
		t.Fatal("Fast-Path Committed state must not enter a new Accept phase")
	}
	if !recovery.Committed {
		t.Fatal("Committed recovery replay did not acknowledge Commit")
	}
	if !recovery.Decision.Attrs.Equal(submit.Merged) {
		t.Fatalf("recovery attrs %+v overturned fast attrs %+v", recovery.Decision.Attrs, submit.Merged)
	}

	for _, id := range cluster.IDs() {
		record, ok := cluster.MustNode(id).Record(submit.Instance)
		if !ok {
			t.Fatalf("node %s missing instance", id)
		}
		if record.Phase != epaxos.PhaseCommitted || !record.FastPath {
			t.Fatalf("node %s changed fast commit: phase=%s fast=%v", id, record.Phase, record.FastPath)
		}
		if !record.Attrs.Equal(submit.Merged) {
			t.Fatalf("node %s attrs changed after recovery", id)
		}
	}
	if promised := cluster.MustNode("dc-a").PromisedBallot(submit.Instance); promised.Term != 2 {
		t.Fatalf("Prepare promise = %+v, want term 2", promised)
	}

	assertSameExecutionState(t, cluster, stores, []epaxos.InstanceID{submit.Instance})
	for id, store := range stores {
		if value, _ := store.Get(key); value != "fast-state" {
			t.Fatalf("node %s final value = %q", id, value)
		}
	}
}
