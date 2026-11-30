package broker

import (
	"errors"
	"testing"
)

func TestBrokerCommitWritesMarkersToAllPartitions(t *testing.T) {
	broker := NewBroker()
	first, err := broker.CreatePartition("orders", 0)
	if err != nil {
		t.Fatal(err)
	}
	second, err := broker.CreatePartition("orders", 1)
	if err != nil {
		t.Fatal(err)
	}
	init, err := broker.InitProducerID("checkout")
	if err != nil {
		t.Fatal(err)
	}

	requests := []AppendBatchRequest{
		{
			ProducerID:      init.ProducerID,
			ProducerEpoch:   init.ProducerEpoch,
			BaseSequence:    0,
			LastSequence:    0,
			TransactionalID: "checkout",
			Records:         []RecordInput{{Value: []byte("p0")}},
		},
		{
			ProducerID:      init.ProducerID,
			ProducerEpoch:   init.ProducerEpoch,
			BaseSequence:    0,
			LastSequence:    0,
			TransactionalID: "checkout",
			Records:         []RecordInput{{Value: []byte("p1")}},
		},
	}
	if _, err := broker.Append(TopicPartition{Topic: "orders", Partition: 0}, requests[0]); err != nil {
		t.Fatal(err)
	}
	if _, err := broker.Append(TopicPartition{Topic: "orders", Partition: 1}, requests[1]); err != nil {
		t.Fatal(err)
	}
	if first.LastStableOffset() != 0 || second.LastStableOffset() != 0 {
		t.Fatalf("pending LSOs: %d, %d", first.LastStableOffset(), second.LastStableOffset())
	}
	info, _ := broker.Coordinator().Transaction("checkout")
	if len(info.Partitions) != 2 {
		t.Fatalf("registered partitions = %+v", info.Partitions)
	}

	if err := broker.CommitTransaction("checkout"); err != nil {
		t.Fatal(err)
	}
	for _, partition := range []*Partition{first, second} {
		if partition.HighWatermark() != 2 || partition.LastStableOffset() != 2 {
			t.Fatalf("partition %s/%d watermarks: HWM=%d LSO=%d",
				partition.Topic(), partition.ID(),
				partition.HighWatermark(), partition.LastStableOffset())
		}
		result, _ := partition.ReadCommitted(0, 10)
		assertOffsets(t, result.Records, 0)
	}
	info, _ = broker.Coordinator().Transaction("checkout")
	if info.State != TransactionCompleteCommit {
		t.Fatalf("coordinator state = %s", info.State)
	}

	if err := broker.CommitTransaction("checkout"); err != nil {
		t.Fatalf("completion replay: %v", err)
	}
	if first.HighWatermark() != 2 || second.HighWatermark() != 2 {
		t.Fatalf("completion replay appended duplicate markers: %d, %d",
			first.HighWatermark(), second.HighWatermark())
	}
}

func TestBrokerReinitializationAbortsZombieTransaction(t *testing.T) {
	broker := NewBroker()
	partition, err := broker.CreatePartition("payments", 0)
	if err != nil {
		t.Fatal(err)
	}
	first, err := broker.InitProducerID("card-charge")
	if err != nil {
		t.Fatal(err)
	}
	oldRequest := AppendBatchRequest{
		ProducerID:      first.ProducerID,
		ProducerEpoch:   first.ProducerEpoch,
		BaseSequence:    0,
		LastSequence:    0,
		TransactionalID: "card-charge",
		Records:         []RecordInput{{Value: []byte("old")}},
	}
	if _, err := broker.Append(TopicPartition{Topic: "payments", Partition: 0}, oldRequest); err != nil {
		t.Fatal(err)
	}

	second, err := broker.InitProducerID("card-charge")
	if err != nil {
		t.Fatal(err)
	}
	if !second.Aborted || second.ProducerEpoch != first.ProducerEpoch+1 {
		t.Fatalf("reinitialization = %+v", second)
	}
	if partition.HighWatermark() != 2 || partition.LastStableOffset() != 2 {
		t.Fatalf("aborted open transaction did not stabilize: HWM=%d LSO=%d",
			partition.HighWatermark(), partition.LastStableOffset())
	}
	aborted := partition.AbortedTransactions()
	if len(aborted) != 1 || aborted[0].FirstOffset != 0 || aborted[0].MarkerOffset != 1 {
		t.Fatalf("aborted index = %+v", aborted)
	}

	oldRequest.BaseSequence = 1
	oldRequest.LastSequence = 1
	oldRequest.Records = []RecordInput{{Value: []byte("zombie")}}
	if _, err := broker.Append(TopicPartition{Topic: "payments", Partition: 0}, oldRequest); !errors.Is(err, ErrProducerFenced) {
		t.Fatalf("broker append with old epoch: got %v, want %v", err, ErrProducerFenced)
	}
	if _, err := partition.AppendBatch(oldRequest); !errors.Is(err, ErrProducerFenced) {
		t.Fatalf("direct partition append with old epoch: got %v, want %v", err, ErrProducerFenced)
	}

	newRequest := AppendBatchRequest{
		ProducerID:      second.ProducerID,
		ProducerEpoch:   second.ProducerEpoch,
		BaseSequence:    0,
		LastSequence:    0,
		TransactionalID: "card-charge",
		Records:         []RecordInput{{Value: []byte("new")}},
	}
	appended, err := broker.Append(TopicPartition{Topic: "payments", Partition: 0}, newRequest)
	if err != nil {
		t.Fatal(err)
	}
	if appended.FirstOffset != 2 {
		t.Fatalf("new epoch first offset = %d, want 2", appended.FirstOffset)
	}
	if err := broker.CommitTransaction("card-charge"); err != nil {
		t.Fatal(err)
	}
	result, _ := partition.ReadCommitted(0, 10)
	assertOffsets(t, result.Records, 2)
	if partition.LastStableOffset() != 4 {
		t.Fatalf("final LSO = %d, want 4", partition.LastStableOffset())
	}
}

func TestBrokerAbortFiltersAllPartitions(t *testing.T) {
	broker := NewBroker()
	first, _ := broker.CreatePartition("ledger", 0)
	second, _ := broker.CreatePartition("ledger", 1)
	init, _ := broker.InitProducerID("transfer")

	for index := range []*Partition{first, second} {
		_, err := broker.Append(
			TopicPartition{Topic: "ledger", Partition: int32(index)},
			AppendBatchRequest{
				ProducerID:      init.ProducerID,
				ProducerEpoch:   init.ProducerEpoch,
				BaseSequence:    0,
				LastSequence:    0,
				TransactionalID: "transfer",
				Records:         []RecordInput{{Value: []byte("abort-me")}},
			},
		)
		if err != nil {
			t.Fatal(err)
		}
	}
	if err := broker.AbortTransaction("transfer"); err != nil {
		t.Fatal(err)
	}
	for _, partition := range []*Partition{first, second} {
		result, _ := partition.ReadCommitted(0, 10)
		if len(result.Records) != 0 {
			t.Fatalf("partition %d leaked aborted records: %+v", partition.ID(), result.Records)
		}
		if len(partition.AbortedTransactions()) != 1 {
			t.Fatalf("partition %d aborted index = %+v",
				partition.ID(), partition.AbortedTransactions())
		}
	}
}
