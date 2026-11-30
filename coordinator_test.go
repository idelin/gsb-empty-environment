package broker

import (
	"errors"
	"testing"
)

func TestTransactionCoordinatorTwoPhaseStateMachine(t *testing.T) {
	coordinator := NewTransactionCoordinator()
	init, err := coordinator.InitProducerID("orders")
	if err != nil {
		t.Fatal(err)
	}
	if init.ProducerEpoch != 0 || init.Aborted {
		t.Fatalf("initial InitProducerID = %+v", init)
	}

	partition := TopicPartition{Topic: "orders", Partition: 0}
	if err := coordinator.AddPartitions("orders", init.ProducerID, init.ProducerEpoch, partition); err != nil {
		t.Fatal(err)
	}
	if err := coordinator.PrepareCommit("orders", init.ProducerID, init.ProducerEpoch); err != nil {
		t.Fatal(err)
	}
	if err := coordinator.CompleteCommit("orders", init.ProducerID, init.ProducerEpoch); err != nil {
		t.Fatal(err)
	}
	if err := coordinator.CompleteCommit("orders", init.ProducerID, init.ProducerEpoch); err != nil {
		t.Fatalf("idempotent complete replay: %v", err)
	}
	info, _ := coordinator.Transaction("orders")
	if info.State != TransactionCompleteCommit {
		t.Fatalf("state = %s, want CompleteCommit", info.State)
	}
	if len(info.Partitions) != 1 || info.Partitions[0] != partition {
		t.Fatalf("partitions = %+v", info.Partitions)
	}

	if err := coordinator.BeginTransaction("orders", init.ProducerID, init.ProducerEpoch); err != nil {
		t.Fatal(err)
	}
	info, _ = coordinator.Transaction("orders")
	if info.State != TransactionOngoing || len(info.Partitions) != 0 {
		t.Fatalf("new transaction = %+v", info)
	}
	if err := coordinator.CompleteAbort("orders", init.ProducerID, init.ProducerEpoch); !errors.Is(err, ErrInvalidStateTransition) {
		t.Fatalf("commit completion without prepare: got %v", err)
	}
}

func TestTransactionCoordinatorZombieEpochIsolation(t *testing.T) {
	coordinator := NewTransactionCoordinator()
	first, _ := coordinator.InitProducerID("zombie")
	partition := TopicPartition{Topic: "events", Partition: 3}
	if err := coordinator.AddPartitions("zombie", first.ProducerID, first.ProducerEpoch, partition); err != nil {
		t.Fatal(err)
	}
	if err := coordinator.PrepareCommit("zombie", first.ProducerID, first.ProducerEpoch); err != nil {
		t.Fatal(err)
	}

	second, err := coordinator.InitProducerID("zombie")
	if err != nil {
		t.Fatal(err)
	}
	if second.ProducerID != first.ProducerID {
		t.Fatalf("producer ID changed: %d -> %d", first.ProducerID, second.ProducerID)
	}
	if second.ProducerEpoch != first.ProducerEpoch+1 {
		t.Fatalf("epoch = %d, want %d", second.ProducerEpoch, first.ProducerEpoch+1)
	}
	if !second.Aborted || second.Previous == nil {
		t.Fatalf("unfinished transaction was not reported as aborted: %+v", second)
	}
	if second.Previous.State != TransactionPrepareCommit ||
		len(second.Previous.Partitions) != 1 ||
		second.Previous.Partitions[0] != partition {
		t.Fatalf("previous snapshot = %+v", second.Previous)
	}
	info, _ := coordinator.Transaction("zombie")
	if info.State != TransactionEmpty || info.ProducerEpoch != second.ProducerEpoch {
		t.Fatalf("post-init transaction = %+v", info)
	}

	if err := coordinator.CompleteCommit("zombie", first.ProducerID, first.ProducerEpoch); !errors.Is(err, ErrProducerFenced) {
		t.Fatalf("zombie complete: got %v, want %v", err, ErrProducerFenced)
	}
	if err := coordinator.BeginTransaction("zombie", first.ProducerID, first.ProducerEpoch); !errors.Is(err, ErrProducerFenced) {
		t.Fatalf("zombie begin: got %v, want %v", err, ErrProducerFenced)
	}
	if err := coordinator.BeginTransaction("zombie", second.ProducerID, second.ProducerEpoch); err != nil {
		t.Fatalf("new epoch begin: %v", err)
	}
}

func TestTransactionCoordinatorAbortReplay(t *testing.T) {
	coordinator := NewTransactionCoordinator()
	init, _ := coordinator.InitProducerID("abort")
	if err := coordinator.BeginTransaction("abort", init.ProducerID, init.ProducerEpoch); err != nil {
		t.Fatal(err)
	}
	if err := coordinator.PrepareAbort("abort", init.ProducerID, init.ProducerEpoch); err != nil {
		t.Fatal(err)
	}
	if err := coordinator.CompleteAbort("abort", init.ProducerID, init.ProducerEpoch); err != nil {
		t.Fatal(err)
	}
	if err := coordinator.CompleteAbort("abort", init.ProducerID, init.ProducerEpoch); err != nil {
		t.Fatalf("abort replay: %v", err)
	}
	if err := coordinator.PrepareCommit("abort", init.ProducerID, init.ProducerEpoch); !errors.Is(err, ErrInvalidStateTransition) {
		t.Fatalf("opposite completion: got %v", err)
	}
}
