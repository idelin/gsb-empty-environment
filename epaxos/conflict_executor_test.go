package epaxos_test

import (
	"errors"
	"reflect"
	"testing"

	epaxos "prescreen.local/ps-df01babca9/epaxos"
)

func TestKeyConflictDetectorStrictCoordinates(t *testing.T) {
	detector := epaxos.KeySetConflictDetector{}
	storageKey := epaxos.Key{Namespace: "storage", Name: "account:42"}
	otherName := epaxos.Key{Namespace: "storage", Name: "account:43"}
	otherNamespace := epaxos.Key{Namespace: "cache", Name: "account:42"}

	first := epaxos.NewKVCommand("first", epaxos.KeyValue{Key: storageKey, Value: "1"})
	sameKey := epaxos.NewKVCommand("same", epaxos.KeyValue{Key: storageKey, Value: "2"})
	differentName := epaxos.NewKVCommand("name", epaxos.KeyValue{Key: otherName, Value: "3"})
	differentNamespace := epaxos.NewKVCommand("ns", epaxos.KeyValue{Key: otherNamespace, Value: "4"})

	if !detector.Conflicts(first, sameKey) {
		t.Fatal("same Namespace/Name must conflict")
	}
	if detector.Conflicts(first, differentName) {
		t.Fatal("different Key.Name must not conflict")
	}
	if detector.Conflicts(first, differentNamespace) {
		t.Fatal("different Key.Namespace must not conflict")
	}
	if got := detector.ConflictKeys(first); !reflect.DeepEqual(got, first.Keys) {
		t.Fatalf("ConflictKeys = %#v, want %#v", got, first.Keys)
	}

	rangeDetector := epaxos.ConflictFunc(func(left, right *epaxos.Command) bool {
		return len(left.Keys) > 0 && len(right.Keys) > 0 && left.Keys[0].Name == "range"
	})
	rangeCommand := epaxos.NewKVCommand("range-command", epaxos.KeyValue{
		Key: epaxos.Key{Namespace: "range-domain", Name: "range"},
	})
	if !rangeDetector.Conflicts(rangeCommand, first) {
		t.Fatal("adapter conflict function was not used")
	}
	if rangeDetector.Conflicts(first, rangeCommand) {
		t.Fatal("adapter policy must inspect the left command")
	}
}

func TestAttributesMergeCanonicalizesUnionAndMaxSeq(t *testing.T) {
	idX := epaxos.InstanceID{Leader: "dc-x", Number: 1}
	idY := epaxos.InstanceID{Leader: "dc-y", Number: 2}
	idZ := epaxos.InstanceID{Leader: "dc-z", Number: 3}

	merged := epaxos.MergeAttributes(
		epaxos.Attributes{Seq: 2, Deps: []epaxos.InstanceID{idX, idY, idX}},
		epaxos.Attributes{Seq: 4, Deps: []epaxos.InstanceID{idY, idZ}},
		epaxos.Attributes{Seq: 3, Deps: []epaxos.InstanceID{idZ}},
	)
	want := epaxos.Attributes{Seq: 4, Deps: []epaxos.InstanceID{idX, idY, idZ}}
	if !merged.Equal(want) {
		t.Fatalf("merged = %+v, want %+v", merged, want)
	}
}

func TestPlanCommittedTarjanCycleBreaksBySeqAndInstanceID(t *testing.T) {
	idA := epaxos.InstanceID{Leader: "dc-a", Number: 1}
	idB := epaxos.InstanceID{Leader: "dc-b", Number: 1}
	idC := epaxos.InstanceID{Leader: "dc-c", Number: 1}
	sharedKey := epaxos.Key{Namespace: "orders", Name: "7"}

	commandA := epaxos.NewKVCommand("A", epaxos.KeyValue{Key: sharedKey, Value: "A"})
	commandB := epaxos.NewKVCommand("B", epaxos.KeyValue{Key: sharedKey, Value: "B"})
	commandC := epaxos.NewKVCommand("C", epaxos.KeyValue{Key: sharedKey, Value: "C"})

	records := []*epaxos.InstanceView{
		{ID: idC, Command: commandC, Phase: epaxos.PhaseCommitted, Attrs: epaxos.Attributes{Seq: 1, Deps: []epaxos.InstanceID{idA}}},
		{ID: idA, Command: commandA, Phase: epaxos.PhaseCommitted, Attrs: epaxos.Attributes{Seq: 3, Deps: []epaxos.InstanceID{idB}}},
		{ID: idB, Command: commandB, Phase: epaxos.PhaseCommitted, Attrs: epaxos.Attributes{Seq: 2, Deps: []epaxos.InstanceID{idA}}},
	}

	plan, err := epaxos.PlanCommitted(records)
	if err != nil {
		t.Fatalf("PlanCommitted error: %v", err)
	}
	wantOrder := []epaxos.InstanceID{idB, idA, idC}
	if !reflect.DeepEqual(plan.Order, wantOrder) {
		t.Fatalf("order = %v, want %v", plan.Order, wantOrder)
	}
	if len(plan.SCCs) != 2 {
		t.Fatalf("SCC count = %d, want 2: %+v", len(plan.SCCs), plan.SCCs)
	}
	if !reflect.DeepEqual(plan.SCCs[0], []epaxos.InstanceID{idB, idA}) {
		t.Fatalf("cycle SCC = %v, want [B A]", plan.SCCs[0])
	}
	if !reflect.DeepEqual(plan.SCCs[1], []epaxos.InstanceID{idC}) {
		t.Fatalf("dependent SCC = %v, want [C]", plan.SCCs[1])
	}

	kv := epaxos.NewKVStore()
	executor := epaxos.NewExecutor(kv)
	byID := map[epaxos.InstanceID]*epaxos.InstanceView{
		idA: records[1],
		idB: records[2],
		idC: records[0],
	}
	if err := executor.ApplyPlan(plan, byID); err != nil {
		t.Fatalf("ApplyPlan error: %v", err)
	}
	if got := kv.Snapshot()[sharedKey]; got != "C" {
		t.Fatalf("final value = %q, want C (B then A then C)", got)
	}
	if history := kv.History(); !reflect.DeepEqual(history, []string{"B", "A", "C"}) {
		t.Fatalf("history = %v", history)
	}

	shuffled := []*epaxos.InstanceView{records[2], records[0], records[1]}
	planAgain, err := epaxos.PlanCommitted(shuffled)
	if err != nil {
		t.Fatalf("shuffled PlanCommitted error: %v", err)
	}
	if !reflect.DeepEqual(planAgain.Order, plan.Order) {
		t.Fatalf("order not deterministic: %v vs %v", planAgain.Order, plan.Order)
	}
}

func TestPlanCommittedRejectsMissingDependency(t *testing.T) {
	id := epaxos.InstanceID{Leader: "a", Number: 1}
	missing := epaxos.InstanceID{Leader: "b", Number: 2}
	record := &epaxos.InstanceView{
		ID:      id,
		Command: epaxos.NewKVCommand("x"),
		Phase:   epaxos.PhaseCommitted,
		Attrs:   epaxos.Attributes{Seq: 1, Deps: []epaxos.InstanceID{missing}},
	}
	_, err := epaxos.PlanCommitted([]*epaxos.InstanceView{record})
	if !errors.Is(err, epaxos.ErrMissingDependency) {
		t.Fatalf("error = %v, want ErrMissingDependency", err)
	}
}

func TestExecutorSuppressesDuplicateCommandID(t *testing.T) {
	key := epaxos.Key{Namespace: "k", Name: "same"}
	command := epaxos.NewKVCommand("client-request-1", epaxos.KeyValue{Key: key, Value: "once"})
	first := epaxos.InstanceID{Leader: "a", Number: 1}
	second := epaxos.InstanceID{Leader: "b", Number: 1}
	records := map[epaxos.InstanceID]*epaxos.InstanceView{
		first:  {ID: first, Command: command, Phase: epaxos.PhaseCommitted},
		second: {ID: second, Command: command, Phase: epaxos.PhaseCommitted},
	}
	plan := epaxos.ExecutionPlan{Order: []epaxos.InstanceID{first, second}}
	kv := epaxos.NewKVStore()
	executor := epaxos.NewExecutor(kv)
	if err := executor.ApplyPlan(plan, records); err != nil {
		t.Fatal(err)
	}
	if history := kv.History(); !reflect.DeepEqual(history, []string{"client-request-1"}) {
		t.Fatalf("duplicate command applied %v", history)
	}
	if applied := executor.AppliedInstances(); !reflect.DeepEqual(applied, []epaxos.InstanceID{first}) {
		t.Fatalf("applied instances = %v", applied)
	}
}
