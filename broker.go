package broker

import "sync"

// Broker is an in-memory integration facade for a set of partitions and one
// transaction coordinator. Transactional operations are serialized so a
// prepare phase cannot race with another append on the same broker.
type Broker struct {
	mu          sync.RWMutex
	partitions  map[TopicPartition]*Partition
	coordinator *TransactionCoordinator
	transaction sync.Mutex
}

// NewBroker creates an empty broker.
func NewBroker() *Broker {
	return NewBrokerWithCoordinator(NewTransactionCoordinator())
}

// NewBrokerWithCoordinator creates an empty broker using an existing
// coordinator.
func NewBrokerWithCoordinator(coordinator *TransactionCoordinator) *Broker {
	if coordinator == nil {
		coordinator = NewTransactionCoordinator()
	}
	return &Broker{
		partitions:  make(map[TopicPartition]*Partition),
		coordinator: coordinator,
	}
}

// Coordinator returns the broker's transaction coordinator.
func (broker *Broker) Coordinator() *TransactionCoordinator {
	return broker.coordinator
}

// CreatePartition creates and registers a partition.
func (broker *Broker) CreatePartition(topic string, partitionID int32) (*Partition, error) {
	if topic == "" || partitionID < 0 {
		return nil, ErrInvalidArgument
	}

	broker.mu.Lock()
	defer broker.mu.Unlock()

	id := TopicPartition{Topic: topic, Partition: partitionID}
	if _, found := broker.partitions[id]; found {
		return nil, ErrPartitionExists
	}
	partition := NewPartition(topic, partitionID)
	broker.partitions[id] = partition
	return partition, nil
}

// Partition returns a registered partition.
func (broker *Broker) Partition(topic string, partitionID int32) (*Partition, bool) {
	broker.mu.RLock()
	defer broker.mu.RUnlock()
	partition, found := broker.partitions[TopicPartition{Topic: topic, Partition: partitionID}]
	return partition, found
}

// InitProducerID allocates a new epoch and aborts any unfinished transaction
// belonging to the previous epoch before the new epoch becomes visible. This is
// the broker-level zombie fencing path.
func (broker *Broker) InitProducerID(transactionalID string) (InitProducerIDResult, error) {
	if transactionalID == "" {
		return InitProducerIDResult{}, ErrInvalidArgument
	}

	broker.transaction.Lock()
	defer broker.transaction.Unlock()

	previous, found := broker.coordinator.Transaction(transactionalID)
	if found &&
		(previous.State == TransactionOngoing ||
			previous.State == TransactionPrepareCommit ||
			previous.State == TransactionPrepareAbort) {
		if err := broker.abortOnPartitions(previous); err != nil {
			return InitProducerIDResult{}, err
		}
	}
	result, err := broker.coordinator.InitProducerID(transactionalID)
	if err != nil {
		return InitProducerIDResult{}, err
	}
	if found {
		for _, id := range previous.Partitions {
			partition, exists := broker.Partition(id.Topic, id.Partition)
			if !exists {
				return InitProducerIDResult{}, ErrPartitionNotFound
			}
			if err := partition.AdvanceProducerEpoch(previous.ProducerID, result.ProducerEpoch); err != nil {
				return InitProducerIDResult{}, err
			}
		}
	}
	return result, nil
}

// InitProducerId is an alias for InitProducerID.
func (broker *Broker) InitProducerId(transactionalID string) (InitProducerIDResult, error) {
	return broker.InitProducerID(transactionalID)
}

// Append appends an idempotent data batch to a partition. For transactional
// data, the coordinator is begun and the partition is registered only after a
// successful append.
func (broker *Broker) Append(id TopicPartition, request AppendBatchRequest) (AppendBatchResult, error) {
	partition, found := broker.Partition(id.Topic, id.Partition)
	if !found {
		return AppendBatchResult{}, ErrPartitionNotFound
	}
	if request.TransactionalID == "" {
		return partition.AppendBatch(request)
	}

	broker.transaction.Lock()
	defer broker.transaction.Unlock()

	if err := broker.coordinator.BeginTransaction(
		request.TransactionalID,
		request.ProducerID,
		request.ProducerEpoch,
	); err != nil {
		return AppendBatchResult{}, err
	}
	result, err := partition.AppendBatch(request)
	if err != nil {
		return AppendBatchResult{}, err
	}
	if err := broker.coordinator.AddPartitions(
		request.TransactionalID,
		request.ProducerID,
		request.ProducerEpoch,
		id,
	); err != nil {
		return AppendBatchResult{}, err
	}
	return result, nil
}

// CommitTransaction prepares and completes the currently registered epoch of a
// transaction, writing COMMIT markers to every participating partition.
func (broker *Broker) CommitTransaction(transactionalID string) error {
	broker.transaction.Lock()
	defer broker.transaction.Unlock()

	info, err := broker.currentTransaction(transactionalID)
	if err != nil {
		return err
	}
	return broker.finishTransaction(info, ControlCommit)
}

// AbortTransaction prepares and completes the currently registered epoch of a
// transaction, writing ABORT markers and populating aborted indexes.
func (broker *Broker) AbortTransaction(transactionalID string) error {
	broker.transaction.Lock()
	defer broker.transaction.Unlock()

	info, err := broker.currentTransaction(transactionalID)
	if err != nil {
		return err
	}
	return broker.finishTransaction(info, ControlAbort)
}

func (broker *Broker) currentTransaction(transactionalID string) (TransactionInfo, error) {
	info, found := broker.coordinator.Transaction(transactionalID)
	if !found {
		return TransactionInfo{}, ErrTransactionNotFound
	}
	return info, nil
}

func (broker *Broker) finishTransaction(info TransactionInfo, control ControlType) error {
	var prepareErr error
	if control == ControlCommit {
		prepareErr = broker.coordinator.PrepareCommit(
			info.TransactionalID,
			info.ProducerID,
			info.ProducerEpoch,
		)
	} else {
		prepareErr = broker.coordinator.PrepareAbort(
			info.TransactionalID,
			info.ProducerID,
			info.ProducerEpoch,
		)
	}
	if prepareErr != nil {
		return prepareErr
	}

	for _, id := range info.Partitions {
		partition, found := broker.Partition(id.Topic, id.Partition)
		if !found {
			return ErrPartitionNotFound
		}
		var err error
		if control == ControlCommit {
			_, err = partition.CommitTransaction(
				info.TransactionalID,
				info.ProducerID,
				info.ProducerEpoch,
			)
		} else {
			_, err = partition.AbortTransaction(
				info.TransactionalID,
				info.ProducerID,
				info.ProducerEpoch,
			)
		}
		if err != nil {
			return err
		}
	}

	if control == ControlCommit {
		return broker.coordinator.CompleteCommit(
			info.TransactionalID,
			info.ProducerID,
			info.ProducerEpoch,
		)
	}
	return broker.coordinator.CompleteAbort(
		info.TransactionalID,
		info.ProducerID,
		info.ProducerEpoch,
	)
}

func (broker *Broker) abortOnPartitions(info TransactionInfo) error {
	for _, id := range info.Partitions {
		partition, found := broker.Partition(id.Topic, id.Partition)
		if !found {
			return ErrPartitionNotFound
		}
		_, err := partition.AbortTransaction(
			info.TransactionalID,
			info.ProducerID,
			info.ProducerEpoch,
		)
		if err != nil && err != ErrTransactionNotFound {
			return err
		}
	}
	return nil
}
