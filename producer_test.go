package broker

import (
	"errors"
	"testing"
)

func appendProducerBatch(t *testing.T, manager *ProducerStateManager, producerID int64, epoch, base, last int32, firstOffset, lastOffset int64) ProducerAppendResult {
	t.Helper()
	result, err := manager.Append(ProducerAppendRequest{
		ProducerID:    producerID,
		ProducerEpoch: epoch,
		BaseSequence:  base,
		LastSequence:  last,
		FirstOffset:   firstOffset,
		LastOffset:    lastOffset,
	})
	if err != nil {
		t.Fatalf("append sequence [%d,%d] failed: %v", base, last, err)
	}
	return result
}

func TestProducerWindowRetriesAndOrdering(t *testing.T) {
	manager := NewProducerStateManager()

	for sequence := int32(0); sequence < 5; sequence++ {
		result := appendProducerBatch(t, manager, 7, 0, sequence, sequence, int64(sequence*2), int64(sequence*2+1))
		if result.Duplicate {
			t.Fatalf("first append of sequence %d reported duplicate", sequence)
		}
	}

	if _, err := manager.Append(ProducerAppendRequest{
		ProducerID:    7,
		ProducerEpoch: 0,
		BaseSequence:  7,
		LastSequence:  7,
		FirstOffset:   10,
		LastOffset:    10,
	}); !errors.Is(err, ErrOutOfOrderSequenceNumber) {
		t.Fatalf("skipped sequence: got %v, want %v", err, ErrOutOfOrderSequenceNumber)
	}

	for sequence := int32(0); sequence < 5; sequence++ {
		result := appendProducerBatch(t, manager, 7, 0, sequence, sequence, 100, 100)
		if !result.Duplicate {
			t.Fatalf("retry of sequence %d was not a duplicate", sequence)
		}
		if result.FirstOffset != int64(sequence*2) || result.LastOffset != int64(sequence*2+1) {
			t.Fatalf("retry of sequence %d returned offsets [%d,%d], want [%d,%d]",
				sequence, result.FirstOffset, result.LastOffset, sequence*2, sequence*2+1)
		}
	}

	appendProducerBatch(t, manager, 7, 0, 5, 5, 10, 10)
	appendProducerBatch(t, manager, 7, 0, 6, 6, 11, 11)

	if _, err := manager.Append(ProducerAppendRequest{
		ProducerID:    7,
		ProducerEpoch: 0,
		BaseSequence:  1,
		LastSequence:  1,
		FirstOffset:   20,
		LastOffset:    20,
	}); !errors.Is(err, ErrDuplicateSequenceNumber) {
		t.Fatalf("evicted retry: got %v, want %v", err, ErrDuplicateSequenceNumber)
	}

	state, found := manager.State(7)
	if !found {
		t.Fatal("producer state not found")
	}
	if state.ExpectedSequence != 7 {
		t.Fatalf("expected next sequence 7, got %d", state.ExpectedSequence)
	}
	if len(state.Recent) != MaxInFlightBatches {
		t.Fatalf("recent window has %d batches, want %d", len(state.Recent), MaxInFlightBatches)
	}
	if state.Recent[0].BaseSequence != 2 || state.Recent[4].BaseSequence != 6 {
		t.Fatalf("unexpected ring contents: %+v", state.Recent)
	}
}

func TestProducerSequenceWrapsAtThirtyOneBits(t *testing.T) {
	manager := NewProducerStateManager()
	if NextSequence(MaxSequence) != 0 {
		t.Fatalf("NextSequence(INT32_MAX) = %d, want 0", NextSequence(MaxSequence))
	}
	if got := SequenceSpan(MaxSequence-1, 0); got != 3 {
		t.Fatalf("wrapping span = %d, want 3", got)
	}

	appendProducerBatch(t, manager, 11, 0, 0, MaxSequence-2, 0, 1)
	crossing := appendProducerBatch(t, manager, 11, 0, MaxSequence-1, 0, 2, 4)
	if crossing.FirstOffset != 2 || crossing.LastOffset != 4 {
		t.Fatalf("crossing batch got offsets [%d,%d]", crossing.FirstOffset, crossing.LastOffset)
	}

	duplicate := appendProducerBatch(t, manager, 11, 0, MaxSequence-1, 0, 50, 51)
	if !duplicate.Duplicate || duplicate.FirstOffset != 2 || duplicate.LastOffset != 4 {
		t.Fatalf("cross-wrap retry = %+v, want duplicate offsets [2,4]", duplicate)
	}

	appendProducerBatch(t, manager, 11, 0, 1, 1, 5, 5)
	state, _ := manager.State(11)
	if state.ExpectedSequence != 2 {
		t.Fatalf("post-wrap expected sequence = %d, want 2", state.ExpectedSequence)
	}

	if _, err := manager.Append(ProducerAppendRequest{
		ProducerID:    11,
		ProducerEpoch: 0,
		BaseSequence:  3,
		LastSequence:  3,
		FirstOffset:   6,
		LastOffset:    6,
	}); !errors.Is(err, ErrOutOfOrderSequenceNumber) {
		t.Fatalf("gap after wrap: got %v, want %v", err, ErrOutOfOrderSequenceNumber)
	}
}

func TestProducerEpochFencingAndReset(t *testing.T) {
	manager := NewProducerStateManager()
	appendProducerBatch(t, manager, 19, 4, 0, 2, 0, 2)

	if _, err := manager.Append(ProducerAppendRequest{
		ProducerID:    19,
		ProducerEpoch: 3,
		BaseSequence:  3,
		LastSequence:  3,
		FirstOffset:   3,
		LastOffset:    3,
	}); !errors.Is(err, ErrProducerFenced) {
		t.Fatalf("old epoch: got %v, want %v", err, ErrProducerFenced)
	}

	if _, err := manager.Append(ProducerAppendRequest{
		ProducerID:    19,
		ProducerEpoch: 5,
		BaseSequence:  1,
		LastSequence:  1,
		FirstOffset:   3,
		LastOffset:    3,
	}); !errors.Is(err, ErrOutOfOrderSequenceNumber) {
		t.Fatalf("new epoch did not restart at zero: got %v", err)
	}

	appendProducerBatch(t, manager, 19, 5, 0, 1, 3, 4)
	state, _ := manager.State(19)
	if state.ProducerEpoch != 5 || state.ExpectedSequence != 2 || len(state.Recent) != 1 {
		t.Fatalf("new epoch state = %+v", state)
	}
}
