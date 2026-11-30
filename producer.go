package broker

import "sync"

const (
	// MaxInFlightBatches is the number of recent producer batches retained per
	// producer for duplicate detection.
	MaxInFlightBatches = 5
)

// ProducerBatchMetadata describes one batch accepted by a producer state
// machine. Offsets are log offsets supplied by the partition.
type ProducerBatchMetadata struct {
	BaseSequence int32
	LastSequence int32
	FirstOffset  int64
	LastOffset   int64
}

// ProducerAppendRequest asks a ProducerStateManager to validate and record an
// idempotent batch. Offsets must already have been assigned by the partition.
type ProducerAppendRequest struct {
	ProducerID    int64
	ProducerEpoch int32
	BaseSequence  int32
	LastSequence  int32
	FirstOffset   int64
	LastOffset    int64
}

// ProducerAppendResult reports the offset assigned to a batch. Duplicate is
// true when the batch was found in the retransmission window and no new log
// entry was appended.
type ProducerAppendResult struct {
	FirstOffset int64
	LastOffset  int64
	Duplicate   bool
}

// ProducerState is a point-in-time snapshot of a producer. Recent is ordered
// from oldest to newest.
type ProducerState struct {
	ProducerID       int64
	ProducerEpoch    int32
	ExpectedSequence int32
	Recent           []ProducerBatchMetadata
}

type producerEntry struct {
	epoch            int32
	expectedSequence int32
	recent           [MaxInFlightBatches]ProducerBatchMetadata
	recentStart      int
	recentLen        int
}

func (entry *producerEntry) reset(epoch int32) {
	entry.epoch = epoch
	entry.expectedSequence = 0
	entry.recent = [MaxInFlightBatches]ProducerBatchMetadata{}
	entry.recentStart = 0
	entry.recentLen = 0
}

func (entry *producerEntry) add(batch ProducerBatchMetadata) {
	if entry.recentLen < MaxInFlightBatches {
		index := (entry.recentStart + entry.recentLen) % MaxInFlightBatches
		entry.recent[index] = batch
		entry.recentLen++
		return
	}
	entry.recent[entry.recentStart] = batch
	entry.recentStart = (entry.recentStart + 1) % MaxInFlightBatches
}

func (entry *producerEntry) findExact(base, last int32) (ProducerBatchMetadata, bool) {
	for index := 0; index < entry.recentLen; index++ {
		batch := entry.recent[(entry.recentStart+index)%MaxInFlightBatches]
		if batch.BaseSequence == base && batch.LastSequence == last {
			return batch, true
		}
	}
	return ProducerBatchMetadata{}, false
}

func (entry *producerEntry) findBase(base int32) bool {
	for index := 0; index < entry.recentLen; index++ {
		batch := entry.recent[(entry.recentStart+index)%MaxInFlightBatches]
		if batch.BaseSequence == base {
			return true
		}
	}
	return false
}

func (entry *producerEntry) snapshot(producerID int64) ProducerState {
	state := ProducerState{
		ProducerID:       producerID,
		ProducerEpoch:    entry.epoch,
		ExpectedSequence: entry.expectedSequence,
		Recent:           make([]ProducerBatchMetadata, 0, entry.recentLen),
	}
	for index := 0; index < entry.recentLen; index++ {
		state.Recent = append(state.Recent,
			entry.recent[(entry.recentStart+index)%MaxInFlightBatches])
	}
	return state
}

// ProducerStateManager tracks idempotent producer state independently for each
// ProducerID. It is safe for concurrent use.
type ProducerStateManager struct {
	mu     sync.RWMutex
	states map[int64]*producerEntry
}

// ProducerStateMachine is an alias emphasizing the state-machine role of
// ProducerStateManager.
type ProducerStateMachine = ProducerStateManager

// NewProducerStateManager creates an empty producer registry.
func NewProducerStateManager() *ProducerStateManager {
	return &ProducerStateManager{states: make(map[int64]*producerEntry)}
}

// NewProducerStateMachine creates an empty producer registry.
func NewProducerStateMachine() *ProducerStateManager {
	return NewProducerStateManager()
}

// Append validates a batch against the producer's epoch and 31-bit sequence
// window, then records it in the five-entry retransmission ring.
//
// The rules are:
//   - a lower epoch is fenced;
//   - a higher epoch resets expectations at sequence zero;
//   - an exact [base,last] hit returns the original offsets as a duplicate;
//   - base == expected accepts the batch;
//   - a sequence after expected is out of order;
//   - anything else is treated as an already-applied duplicate.
func (manager *ProducerStateManager) Append(request ProducerAppendRequest) (ProducerAppendResult, error) {
	if request.ProducerID < 0 ||
		request.ProducerEpoch < 0 ||
		!validSequence(request.BaseSequence) ||
		!validSequence(request.LastSequence) ||
		request.FirstOffset < 0 ||
		request.LastOffset < request.FirstOffset {
		return ProducerAppendResult{}, ErrInvalidArgument
	}

	manager.mu.Lock()
	defer manager.mu.Unlock()

	entry, exists := manager.states[request.ProducerID]
	if !exists {
		entry = &producerEntry{}
		entry.reset(request.ProducerEpoch)
		manager.states[request.ProducerID] = entry
	}

	if request.ProducerEpoch < entry.epoch {
		return ProducerAppendResult{}, ErrProducerFenced
	}
	if request.ProducerEpoch > entry.epoch {
		entry.reset(request.ProducerEpoch)
	}

	if duplicate, found := entry.findExact(request.BaseSequence, request.LastSequence); found {
		return ProducerAppendResult{
			FirstOffset: duplicate.FirstOffset,
			LastOffset:  duplicate.LastOffset,
			Duplicate:   true,
		}, nil
	}

	if request.BaseSequence == entry.expectedSequence {
		batch := ProducerBatchMetadata{
			BaseSequence: request.BaseSequence,
			LastSequence: request.LastSequence,
			FirstOffset:  request.FirstOffset,
			LastOffset:   request.LastOffset,
		}
		entry.add(batch)
		entry.expectedSequence = NextSequence(request.LastSequence)
		return ProducerAppendResult{
			FirstOffset: request.FirstOffset,
			LastOffset:  request.LastOffset,
		}, nil
	}

	if sequenceIsAhead(request.BaseSequence, entry.expectedSequence) {
		return ProducerAppendResult{}, ErrOutOfOrderSequenceNumber
	}
	if entry.findBase(request.BaseSequence) {
		return ProducerAppendResult{}, ErrOutOfOrderSequenceNumber
	}
	return ProducerAppendResult{}, ErrDuplicateSequenceNumber
}

// AdvanceEpoch installs a producer epoch without appending a batch. A lower
// epoch is fenced; a higher epoch resets sequence expectations to zero.
func (manager *ProducerStateManager) AdvanceEpoch(producerID int64, epoch int32) error {
	if producerID < 0 || epoch < 0 {
		return ErrInvalidArgument
	}

	manager.mu.Lock()
	defer manager.mu.Unlock()

	entry, exists := manager.states[producerID]
	if !exists {
		entry = &producerEntry{}
		entry.reset(epoch)
		manager.states[producerID] = entry
		return nil
	}
	if epoch < entry.epoch {
		return ErrProducerFenced
	}
	if epoch > entry.epoch {
		entry.reset(epoch)
	}
	return nil
}

// State returns a snapshot of one producer, if it has been observed.
func (manager *ProducerStateManager) State(producerID int64) (ProducerState, bool) {
	manager.mu.RLock()
	defer manager.mu.RUnlock()

	entry, exists := manager.states[producerID]
	if !exists {
		return ProducerState{}, false
	}
	return entry.snapshot(producerID), true
}
