package broker

import (
	"sort"
	"sync"
)

// TransactionState is the coordinator's two-phase transaction state.
type TransactionState uint8

const (
	TransactionEmpty TransactionState = iota
	TransactionOngoing
	TransactionPrepareCommit
	TransactionPrepareAbort
	TransactionCompleteCommit
	TransactionCompleteAbort
)

// String returns the protocol spelling of the transaction state.
func (state TransactionState) String() string {
	switch state {
	case TransactionEmpty:
		return "Empty"
	case TransactionOngoing:
		return "Ongoing"
	case TransactionPrepareCommit:
		return "PrepareCommit"
	case TransactionPrepareAbort:
		return "PrepareAbort"
	case TransactionCompleteCommit:
		return "CompleteCommit"
	case TransactionCompleteAbort:
		return "CompleteAbort"
	default:
		return "Unknown"
	}
}

// IsTerminal reports whether the transaction reached a completed state.
func (state TransactionState) IsTerminal() bool {
	return state == TransactionCompleteCommit || state == TransactionCompleteAbort
}

func (state TransactionState) isUnfinished() bool {
	return state == TransactionOngoing ||
		state == TransactionPrepareCommit ||
		state == TransactionPrepareAbort
}

// TopicPartition identifies a partition registered with a transaction.
type TopicPartition struct {
	Topic     string
	Partition int32
}

// TransactionInfo is a point-in-time transaction snapshot.
type TransactionInfo struct {
	TransactionalID string
	ProducerID      int64
	ProducerEpoch   int32
	State           TransactionState
	Partitions      []TopicPartition
}

// InitProducerIDResult describes the epoch assigned by InitProducerID. When a
// previous transaction was unfinished, Previous contains its exact identity
// and Aborted is true. The caller can use that snapshot to write ABORT control
// batches to every registered partition.
type InitProducerIDResult struct {
	ProducerID    int64
	ProducerEpoch int32
	Aborted       bool
	Previous      *TransactionInfo
}

type coordinatorTransaction struct {
	transactionalID string
	producerID      int64
	producerEpoch   int32
	state           TransactionState
	partitions      map[TopicPartition]struct{}
}

func (transaction *coordinatorTransaction) snapshot() TransactionInfo {
	partitions := make([]TopicPartition, 0, len(transaction.partitions))
	for partition := range transaction.partitions {
		partitions = append(partitions, partition)
	}
	sort.Slice(partitions, func(left, right int) bool {
		if partitions[left].Topic != partitions[right].Topic {
			return partitions[left].Topic < partitions[right].Topic
		}
		return partitions[left].Partition < partitions[right].Partition
	})
	return TransactionInfo{
		TransactionalID: transaction.transactionalID,
		ProducerID:      transaction.producerID,
		ProducerEpoch:   transaction.producerEpoch,
		State:           transaction.state,
		Partitions:      partitions,
	}
}

// TransactionCoordinator owns transactional IDs and drives the strict two-phase
// Empty -> Ongoing -> Prepare* -> Complete* state machine. It is safe for
// concurrent use.
type TransactionCoordinator struct {
	mu             sync.RWMutex
	nextProducerID int64
	transactions   map[string]*coordinatorTransaction
}

// NewTransactionCoordinator creates a coordinator that allocates producer IDs
// starting at one.
func NewTransactionCoordinator() *TransactionCoordinator {
	return NewTransactionCoordinatorWithProducerID(1)
}

// NewTransactionCoordinatorWithProducerID creates a coordinator with a custom
// first producer ID.
func NewTransactionCoordinatorWithProducerID(firstProducerID int64) *TransactionCoordinator {
	if firstProducerID < 0 {
		firstProducerID = 0
	}
	return &TransactionCoordinator{
		nextProducerID: firstProducerID,
		transactions:   make(map[string]*coordinatorTransaction),
	}
}

// InitProducerID allocates or advances a transactional producer epoch. Calling
// it for the same TransactionalID bumps the epoch. Any unfinished transaction
// is detached and reported as Previous with Aborted set, which provides the
// old identity needed to write ABORT markers and fence zombie requests.
func (coordinator *TransactionCoordinator) InitProducerID(transactionalID string) (InitProducerIDResult, error) {
	if transactionalID == "" {
		return InitProducerIDResult{}, ErrInvalidArgument
	}

	coordinator.mu.Lock()
	defer coordinator.mu.Unlock()

	if existing, found := coordinator.transactions[transactionalID]; found {
		if existing.producerEpoch == int32(1<<31-1) {
			return InitProducerIDResult{}, ErrInvalidArgument
		}
		previous := existing.snapshot()
		aborted := existing.state.isUnfinished()
		existing.producerEpoch++
		existing.state = TransactionEmpty
		existing.partitions = make(map[TopicPartition]struct{})

		result := InitProducerIDResult{
			ProducerID:    existing.producerID,
			ProducerEpoch: existing.producerEpoch,
			Aborted:       aborted,
		}
		if aborted {
			result.Previous = &previous
		}
		return result, nil
	}

	if coordinator.nextProducerID < 0 || coordinator.nextProducerID == int64(1<<63-1) {
		return InitProducerIDResult{}, ErrInvalidArgument
	}
	transaction := &coordinatorTransaction{
		transactionalID: transactionalID,
		producerID:      coordinator.nextProducerID,
		producerEpoch:   0,
		state:           TransactionEmpty,
		partitions:      make(map[TopicPartition]struct{}),
	}
	coordinator.nextProducerID++
	coordinator.transactions[transactionalID] = transaction
	return InitProducerIDResult{
		ProducerID:    transaction.producerID,
		ProducerEpoch: transaction.producerEpoch,
	}, nil
}

// InitProducerId is an alias for InitProducerID.
func (coordinator *TransactionCoordinator) InitProducerId(transactionalID string) (InitProducerIDResult, error) {
	return coordinator.InitProducerID(transactionalID)
}

// BeginTransaction moves an empty or previously completed transaction to
// Ongoing. Repeating BeginTransaction for an Ongoing transaction is a no-op.
func (coordinator *TransactionCoordinator) BeginTransaction(transactionalID string, producerID int64, producerEpoch int32) error {
	coordinator.mu.Lock()
	defer coordinator.mu.Unlock()

	transaction, err := coordinator.matchLocked(transactionalID, producerID, producerEpoch)
	if err != nil {
		return err
	}
	if transaction.state == TransactionOngoing {
		return nil
	}
	if transaction.state == TransactionEmpty || transaction.state.IsTerminal() {
		transaction.state = TransactionOngoing
		transaction.partitions = make(map[TopicPartition]struct{})
		return nil
	}
	return ErrInvalidStateTransition
}

// AddPartitions attaches partitions to an Ongoing transaction. It implicitly
// begins an empty or completed transaction, matching the coordinator behavior
// used when a producer first writes transactional data.
func (coordinator *TransactionCoordinator) AddPartitions(transactionalID string, producerID int64, producerEpoch int32, partitions ...TopicPartition) error {
	coordinator.mu.Lock()
	defer coordinator.mu.Unlock()

	transaction, err := coordinator.matchLocked(transactionalID, producerID, producerEpoch)
	if err != nil {
		return err
	}
	switch {
	case transaction.state == TransactionEmpty || transaction.state.IsTerminal():
		transaction.state = TransactionOngoing
		transaction.partitions = make(map[TopicPartition]struct{})
	case transaction.state != TransactionOngoing:
		return ErrInvalidStateTransition
	}
	for _, partition := range partitions {
		if partition.Topic == "" || partition.Partition < 0 {
			return ErrInvalidArgument
		}
		transaction.partitions[partition] = struct{}{}
	}
	return nil
}

// AddPartition is the single-partition convenience form of AddPartitions.
func (coordinator *TransactionCoordinator) AddPartition(transactionalID string, producerID int64, producerEpoch int32, partition TopicPartition) error {
	return coordinator.AddPartitions(transactionalID, producerID, producerEpoch, partition)
}

// PrepareCommit performs the prepare phase of a commit.
func (coordinator *TransactionCoordinator) PrepareCommit(transactionalID string, producerID int64, producerEpoch int32) error {
	coordinator.mu.Lock()
	defer coordinator.mu.Unlock()

	transaction, err := coordinator.matchLocked(transactionalID, producerID, producerEpoch)
	if err != nil {
		return err
	}
	switch transaction.state {
	case TransactionOngoing:
		transaction.state = TransactionPrepareCommit
		return nil
	case TransactionPrepareCommit, TransactionCompleteCommit:
		return nil
	default:
		return ErrInvalidStateTransition
	}
}

// CompleteCommit finishes a prepared commit. Replaying CompleteCommit for the
// same producer epoch is idempotent.
func (coordinator *TransactionCoordinator) CompleteCommit(transactionalID string, producerID int64, producerEpoch int32) error {
	coordinator.mu.Lock()
	defer coordinator.mu.Unlock()

	transaction, err := coordinator.matchLocked(transactionalID, producerID, producerEpoch)
	if err != nil {
		return err
	}
	switch transaction.state {
	case TransactionPrepareCommit:
		transaction.state = TransactionCompleteCommit
		return nil
	case TransactionCompleteCommit:
		return nil
	default:
		return ErrInvalidStateTransition
	}
}

// PrepareAbort performs the prepare phase of an abort.
func (coordinator *TransactionCoordinator) PrepareAbort(transactionalID string, producerID int64, producerEpoch int32) error {
	coordinator.mu.Lock()
	defer coordinator.mu.Unlock()

	transaction, err := coordinator.matchLocked(transactionalID, producerID, producerEpoch)
	if err != nil {
		return err
	}
	switch transaction.state {
	case TransactionOngoing:
		transaction.state = TransactionPrepareAbort
		return nil
	case TransactionPrepareAbort, TransactionCompleteAbort:
		return nil
	default:
		return ErrInvalidStateTransition
	}
}

// CompleteAbort finishes a prepared abort. Replaying CompleteAbort for the same
// producer epoch is idempotent.
func (coordinator *TransactionCoordinator) CompleteAbort(transactionalID string, producerID int64, producerEpoch int32) error {
	coordinator.mu.Lock()
	defer coordinator.mu.Unlock()

	transaction, err := coordinator.matchLocked(transactionalID, producerID, producerEpoch)
	if err != nil {
		return err
	}
	switch transaction.state {
	case TransactionPrepareAbort:
		transaction.state = TransactionCompleteAbort
		return nil
	case TransactionCompleteAbort:
		return nil
	default:
		return ErrInvalidStateTransition
	}
}

// Transaction returns a snapshot for a TransactionalID.
func (coordinator *TransactionCoordinator) Transaction(transactionalID string) (TransactionInfo, bool) {
	coordinator.mu.RLock()
	defer coordinator.mu.RUnlock()

	transaction, found := coordinator.transactions[transactionalID]
	if !found {
		return TransactionInfo{}, false
	}
	return transaction.snapshot(), true
}

// State returns only the current state for a TransactionalID.
func (coordinator *TransactionCoordinator) State(transactionalID string) (TransactionState, bool) {
	transaction, found := coordinator.Transaction(transactionalID)
	if !found {
		return TransactionEmpty, false
	}
	return transaction.State, true
}

func (coordinator *TransactionCoordinator) matchLocked(transactionalID string, producerID int64, producerEpoch int32) (*coordinatorTransaction, error) {
	if transactionalID == "" || producerID < 0 || producerEpoch < 0 {
		return nil, ErrInvalidArgument
	}
	transaction, found := coordinator.transactions[transactionalID]
	if !found {
		return nil, ErrTransactionNotFound
	}
	if transaction.producerID != producerID || transaction.producerEpoch != producerEpoch {
		return nil, ErrProducerFenced
	}
	return transaction, nil
}
