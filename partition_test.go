package broker

import (
	"fmt"
	"sort"
	"sync"
	"testing"
)

func appendPartitionRecord(t *testing.T, partition *Partition, producerID int64, epoch int32, transactionalID string, sequence int32, value string) AppendBatchResult {
	t.Helper()
	result, err := partition.AppendBatch(AppendBatchRequest{
		ProducerID:      producerID,
		ProducerEpoch:   epoch,
		BaseSequence:    sequence,
		LastSequence:    sequence,
		TransactionalID: transactionalID,
		Records: []RecordInput{{
			Key:   []byte(transactionalID),
			Value: []byte(value),
		}},
	})
	if err != nil {
		t.Fatalf("append %q sequence %d: %v", value, sequence, err)
	}
	return result
}

func assertOffsets(t *testing.T, records []Record, expected ...int64) {
	t.Helper()
	if len(records) != len(expected) {
		t.Fatalf("record count = %d, want %d: %+v", len(records), len(expected), records)
	}
	for index, record := range records {
		if record.Offset != expected[index] {
			t.Fatalf("record %d offset = %d, want %d", index, record.Offset, expected[index])
		}
	}
}

func TestPartitionLSOAndReadCommittedFiltering(t *testing.T) {
	partition := NewPartition("orders", 0)

	appendPartitionRecord(t, partition, 10, 0, "tx-a", 0, "a")
	appendPartitionRecord(t, partition, 11, 0, "tx-b", 0, "b")
	if partition.HighWatermark() != 2 || partition.LastStableOffset() != 0 {
		t.Fatalf("after two pending transactions: HWM=%d LSO=%d",
			partition.HighWatermark(), partition.LastStableOffset())
	}
	result, err := partition.ReadCommitted(0, 10)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Records) != 0 || result.LastStableOffset != 0 {
		t.Fatalf("read_committed below LSO returned %+v", result)
	}
	uncommitted, _ := partition.ReadUncommitted(0, 10)
	assertOffsets(t, uncommitted.Records, 0, 1)

	abortB, err := partition.AbortTransaction("tx-b", 11, 0)
	if err != nil {
		t.Fatal(err)
	}
	if abortB.MarkerOffset != 2 || partition.HighWatermark() != 3 || partition.LastStableOffset() != 0 {
		t.Fatalf("after abort B: marker=%d HWM=%d LSO=%d",
			abortB.MarkerOffset, partition.HighWatermark(), partition.LastStableOffset())
	}
	aborted := partition.AbortedTransactions()
	if len(aborted) != 1 ||
		aborted[0].FirstOffset != 1 ||
		aborted[0].LastOffset != 1 ||
		aborted[0].MarkerOffset != 2 {
		t.Fatalf("aborted index = %+v", aborted)
	}

	appendPartitionRecord(t, partition, 12, 0, "tx-c", 0, "c")
	commitA, err := partition.CommitTransaction("tx-a", 10, 0)
	if err != nil {
		t.Fatal(err)
	}
	if commitA.MarkerOffset != 4 {
		t.Fatalf("commit A marker = %d, want 4", commitA.MarkerOffset)
	}
	if partition.HighWatermark() != 5 || partition.LastStableOffset() != 3 {
		t.Fatalf("LSO did not jump to pending C: HWM=%d LSO=%d",
			partition.HighWatermark(), partition.LastStableOffset())
	}

	result, _ = partition.ReadCommitted(0, 10)
	assertOffsets(t, result.Records, 0)
	for _, record := range result.Records {
		if record.Offset >= result.LastStableOffset {
			t.Fatalf("read_committed returned offset %d at LSO %d", record.Offset, result.LastStableOffset)
		}
	}

	abortC, err := partition.AbortTransaction("tx-c", 12, 0)
	if err != nil {
		t.Fatal(err)
	}
	if abortC.MarkerOffset != 5 || partition.LastStableOffset() != 6 {
		t.Fatalf("LSO did not advance after final abort: marker=%d LSO=%d",
			abortC.MarkerOffset, partition.LastStableOffset())
	}
	if pending := partition.PendingTransactions(); len(pending) != 0 {
		t.Fatalf("pending transactions after abort = %+v", pending)
	}
	if aborted = partition.AbortedTransactions(); len(aborted) != 2 {
		t.Fatalf("aborted index size = %d, want 2", len(aborted))
	}

	result, _ = partition.ReadCommitted(0, 10)
	assertOffsets(t, result.Records, 0)
	if result.NextOffset != 6 {
		t.Fatalf("read_committed next offset = %d, want 6", result.NextOffset)
	}
	uncommitted, _ = partition.ReadUncommitted(0, 10)
	assertOffsets(t, uncommitted.Records, 0, 1, 3)

	// Reusing the TransactionalID with a new epoch must not inherit the old
	// aborted index entry.
	appendPartitionRecord(t, partition, 12, 1, "tx-c", 0, "c-new")
	if partition.LastStableOffset() != 6 {
		t.Fatalf("new transaction LSO = %d, want 6", partition.LastStableOffset())
	}
	if _, err := partition.CommitTransaction("tx-c", 12, 1); err != nil {
		t.Fatal(err)
	}
	if partition.LastStableOffset() != 8 {
		t.Fatalf("final LSO = %d, want 8", partition.LastStableOffset())
	}

	firstPage, _ := partition.ReadCommitted(0, 1)
	assertOffsets(t, firstPage.Records, 0)
	if firstPage.NextOffset != 1 {
		t.Fatalf("first page next offset = %d, want 1", firstPage.NextOffset)
	}
	secondPage, _ := partition.ReadCommitted(firstPage.NextOffset, 10)
	assertOffsets(t, secondPage.Records, 6)
}

func TestPartitionIdempotentAppendPreservesLSO(t *testing.T) {
	partition := NewPartition("events", 2)
	request := AppendBatchRequest{
		ProducerID:    21,
		ProducerEpoch: 3,
		BaseSequence:  0,
		LastSequence:  1,
		Records: []RecordInput{
			{Value: []byte("one")},
			{Value: []byte("two")},
		},
	}
	first, err := partition.AppendBatch(request)
	if err != nil {
		t.Fatal(err)
	}
	duplicate, err := partition.AppendBatch(request)
	if err != nil {
		t.Fatal(err)
	}
	if !duplicate.Duplicate ||
		duplicate.FirstOffset != first.FirstOffset ||
		duplicate.LastOffset != first.LastOffset {
		t.Fatalf("duplicate = %+v, first = %+v", duplicate, first)
	}
	if partition.HighWatermark() != 2 || partition.LastStableOffset() != 2 {
		t.Fatalf("duplicate changed offsets: HWM=%d LSO=%d",
			partition.HighWatermark(), partition.LastStableOffset())
	}
}

func TestPartitionReadPaginatesInsideBatch(t *testing.T) {
	partition := NewPartition("paging", 0)
	_, err := partition.AppendBatch(AppendBatchRequest{
		ProducerID:    30,
		ProducerEpoch: 0,
		BaseSequence:  0,
		LastSequence:  2,
		Records: []RecordInput{
			{Value: []byte("zero")},
			{Value: []byte("one")},
			{Value: []byte("two")},
		},
	})
	if err != nil {
		t.Fatal(err)
	}

	first, err := partition.ReadCommitted(0, 1)
	if err != nil {
		t.Fatal(err)
	}
	assertOffsets(t, first.Records, 0)
	if first.NextOffset != 1 || first.LastStableOffset != 3 {
		t.Fatalf("first page = %+v", first)
	}
	second, err := partition.ReadCommitted(first.NextOffset, 1)
	if err != nil {
		t.Fatal(err)
	}
	assertOffsets(t, second.Records, 1)
	if second.NextOffset != 2 {
		t.Fatalf("second page next offset = %d, want 2", second.NextOffset)
	}
}

func TestPartitionConcurrentTransactionsInterleave(t *testing.T) {
	partition := NewPartition("parallel", 1)
	const transactionCount = 12

	type appendOutcome struct {
		index  int
		offset int64
		err    error
	}
	outcomes := make(chan appendOutcome, transactionCount)
	var appenders sync.WaitGroup
	for index := 0; index < transactionCount; index++ {
		appenders.Add(1)
		go func(index int) {
			defer appenders.Done()
			result, err := partition.AppendBatch(AppendBatchRequest{
				ProducerID:      int64(100 + index),
				ProducerEpoch:   0,
				BaseSequence:    0,
				LastSequence:    0,
				TransactionalID: fmt.Sprintf("tx-%02d", index),
				Records:         []RecordInput{{Value: []byte(fmt.Sprintf("value-%02d", index))}},
			})
			outcomes <- appendOutcome{index: index, offset: result.FirstOffset, err: err}
		}(index)
	}
	appenders.Wait()
	close(outcomes)

	offsets := make([]int64, transactionCount)
	for outcome := range outcomes {
		if outcome.err != nil {
			t.Fatalf("concurrent append %d: %v", outcome.index, outcome.err)
		}
		offsets[outcome.index] = outcome.offset
	}
	if partition.HighWatermark() != transactionCount {
		t.Fatalf("HWM = %d, want %d", partition.HighWatermark(), transactionCount)
	}
	if partition.LastStableOffset() != 0 {
		t.Fatalf("LSO with all transactions pending = %d, want 0", partition.LastStableOffset())
	}
	if len(partition.PendingTransactions()) != transactionCount {
		t.Fatalf("pending transactions = %d, want %d",
			len(partition.PendingTransactions()), transactionCount)
	}

	var finishers sync.WaitGroup
	finishErrors := make(chan error, transactionCount)
	for index := 0; index < transactionCount; index++ {
		finishers.Add(1)
		go func(index int) {
			defer finishers.Done()
			transactionalID := fmt.Sprintf("tx-%02d", index)
			producerID := int64(100 + index)
			var err error
			if index%2 == 0 {
				_, err = partition.CommitTransaction(transactionalID, producerID, 0)
			} else {
				_, err = partition.AbortTransaction(transactionalID, producerID, 0)
			}
			finishErrors <- err
		}(index)
	}
	finishers.Wait()
	close(finishErrors)
	for err := range finishErrors {
		if err != nil {
			t.Fatalf("concurrent finish: %v", err)
		}
	}

	if partition.HighWatermark() != transactionCount*2 {
		t.Fatalf("final HWM = %d, want %d", partition.HighWatermark(), transactionCount*2)
	}
	if partition.LastStableOffset() != transactionCount*2 {
		t.Fatalf("final LSO = %d, want %d", partition.LastStableOffset(), transactionCount*2)
	}
	if len(partition.AbortedTransactions()) != transactionCount/2 {
		t.Fatalf("aborted index size = %d, want %d",
			len(partition.AbortedTransactions()), transactionCount/2)
	}

	committedOffsets := make([]int64, 0, transactionCount/2)
	abortedOffsets := make(map[int64]struct{}, transactionCount/2)
	for index := 0; index < transactionCount; index++ {
		if index%2 == 0 {
			committedOffsets = append(committedOffsets, offsets[index])
		} else {
			abortedOffsets[offsets[index]] = struct{}{}
		}
	}
	sort.Slice(committedOffsets, func(left, right int) bool {
		return committedOffsets[left] < committedOffsets[right]
	})

	committed, err := partition.ReadCommitted(0, 0)
	if err != nil {
		t.Fatal(err)
	}
	assertOffsets(t, committed.Records, committedOffsets...)
	for _, record := range committed.Records {
		if _, aborted := abortedOffsets[record.Offset]; aborted {
			t.Fatalf("read_committed leaked aborted offset %d", record.Offset)
		}
	}
	all, _ := partition.ReadUncommitted(0, 0)
	if len(all.Records) != transactionCount {
		t.Fatalf("read_uncommitted returned %d records, want %d", len(all.Records), transactionCount)
	}
}
