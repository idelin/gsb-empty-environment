package broker

import (
	"sort"
	"sync"
)

// ControlType is the type of a transaction control batch.
type ControlType uint8

const (
	ControlNone ControlType = iota
	ControlCommit
	ControlAbort
)

// String returns the protocol spelling of a control marker.
func (control ControlType) String() string {
	switch control {
	case ControlCommit:
		return "COMMIT"
	case ControlAbort:
		return "ABORT"
	default:
		return "NONE"
	}
}

// RecordInput is a record supplied by a producer. Offsets are assigned by the
// partition.
type RecordInput struct {
	Key     []byte
	Value   []byte
	Headers map[string][]byte
}

// Record is a stored log record.
type Record struct {
	Offset  int64
	Key     []byte
	Value   []byte
	Headers map[string][]byte
}

// TransactionKey identifies a partition-local transaction instance. Including
// the producer epoch prevents an aborted transaction from filtering data from a
// later transaction that reused the same TransactionalID and ProducerID.
type TransactionKey struct {
	TransactionalID string
	ProducerID      int64
	ProducerEpoch   int32
}

// PendingTransaction is a transaction that has written data but has not yet
// written its COMMIT or ABORT control marker on this partition.
type PendingTransaction struct {
	TransactionalID string
	ProducerID      int64
	ProducerEpoch   int32
	FirstOffset     int64
	LastOffset      int64
	BatchCount      int
}

// AbortedTransaction is one entry in the partition's aborted-transaction
// index. [FirstOffset, LastOffset] covers aborted data batches; MarkerOffset is
// the ABORT control batch's own offset.
type AbortedTransaction struct {
	TransactionalID string
	ProducerID      int64
	ProducerEpoch   int32
	FirstOffset     int64
	LastOffset      int64
	MarkerOffset    int64
}

// BatchInfo describes a stored data or control batch.
type BatchInfo struct {
	FirstOffset     int64
	LastOffset      int64
	ProducerID      int64
	ProducerEpoch   int32
	BaseSequence    int32
	LastSequence    int32
	TransactionalID string
	Transactional   bool
	Control         bool
	ControlType     ControlType
	RecordCount     int
}

// AppendBatchRequest appends one idempotent data batch. A non-empty
// TransactionalID makes the batch transactional.
type AppendBatchRequest struct {
	ProducerID      int64
	ProducerEpoch   int32
	BaseSequence    int32
	LastSequence    int32
	TransactionalID string
	Records         []RecordInput
}

// AppendBatchResult describes a successful append or idempotent replay.
type AppendBatchResult struct {
	FirstOffset      int64
	LastOffset       int64
	Duplicate        bool
	HighWatermark    int64
	LastStableOffset int64
}

// ControlBatchResult describes a transaction control marker append.
type ControlBatchResult struct {
	MarkerOffset     int64
	ControlType      ControlType
	Duplicate        bool
	HighWatermark    int64
	LastStableOffset int64
}

// IsolationLevel selects which part of the log a consumer may observe.
type IsolationLevel uint8

const (
	ReadUncommitted IsolationLevel = iota
	ReadCommitted
)

// ReadOptions controls a partition read. MaxRecords <= 0 means no record cap.
type ReadOptions struct {
	StartOffset int64
	MaxRecords  int
	Isolation   IsolationLevel
}

// ReadResult contains visible records and the watermarks observed during the
// read. NextOffset is the position at which a continuation read should start.
type ReadResult struct {
	Records          []Record
	NextOffset       int64
	HighWatermark    int64
	LastStableOffset int64
}

type storedBatch struct {
	info           BatchInfo
	key            TransactionKey
	records        []Record
	transactionKey bool
}

type completedTransaction struct {
	controlType ControlType
	marker      int64
}

// Partition is a single-partition log with idempotent producer state,
// partition-local transaction state, LSO calculation, and read isolation. It is
// safe for concurrent use.
type Partition struct {
	mu          sync.RWMutex
	topic       string
	partitionID int32
	highWater   int64
	batches     []storedBatch
	producers   *ProducerStateManager
	pending     map[TransactionKey]*PendingTransaction
	aborted     map[TransactionKey][]AbortedTransaction
	completed   map[TransactionKey]completedTransaction
}

// NewPartition creates an empty partition.
func NewPartition(topic string, partitionID int32) *Partition {
	return &Partition{
		topic:       topic,
		partitionID: partitionID,
		producers:   NewProducerStateManager(),
		pending:     make(map[TransactionKey]*PendingTransaction),
		aborted:     make(map[TransactionKey][]AbortedTransaction),
		completed:   make(map[TransactionKey]completedTransaction),
	}
}

// Topic returns the partition's topic name.
func (partition *Partition) Topic() string {
	return partition.topic
}

// ID returns the partition index.
func (partition *Partition) ID() int32 {
	return partition.partitionID
}

// HighWatermark returns the exclusive end offset of the log.
func (partition *Partition) HighWatermark() int64 {
	partition.mu.RLock()
	defer partition.mu.RUnlock()
	return partition.highWater
}

// LogEndOffset is an alias for HighWatermark in this single-replica model.
func (partition *Partition) LogEndOffset() int64 {
	return partition.HighWatermark()
}

// LastStableOffset returns min(first offset of every pending transaction,
// HighWatermark). Offsets below the returned value are stable for
// read_committed consumers.
func (partition *Partition) LastStableOffset() int64 {
	partition.mu.RLock()
	defer partition.mu.RUnlock()
	return partition.lastStableOffsetLocked()
}

// LSO is a short alias for LastStableOffset.
func (partition *Partition) LSO() int64 {
	return partition.LastStableOffset()
}

func (partition *Partition) lastStableOffsetLocked() int64 {
	stable := partition.highWater
	for _, pending := range partition.pending {
		if pending.FirstOffset < stable {
			stable = pending.FirstOffset
		}
	}
	return stable
}

// AppendBatch validates the producer sequence and appends a data batch. A
// duplicate batch consumes no offsets and returns its original first offset.
func (partition *Partition) AppendBatch(request AppendBatchRequest) (AppendBatchResult, error) {
	recordCount := len(request.Records)
	if recordCount == 0 ||
		request.ProducerID < 0 ||
		request.ProducerEpoch < 0 ||
		!validSequence(request.BaseSequence) ||
		!validSequence(request.LastSequence) {
		return AppendBatchResult{}, ErrInvalidArgument
	}
	if SequenceSpan(request.BaseSequence, request.LastSequence) != int64(recordCount) {
		return AppendBatchResult{}, ErrInvalidArgument
	}
	partition.mu.Lock()
	defer partition.mu.Unlock()

	firstOffset := partition.highWater
	lastOffset := firstOffset + int64(recordCount) - 1
	producerResult, err := partition.producers.Append(ProducerAppendRequest{
		ProducerID:    request.ProducerID,
		ProducerEpoch: request.ProducerEpoch,
		BaseSequence:  request.BaseSequence,
		LastSequence:  request.LastSequence,
		FirstOffset:   firstOffset,
		LastOffset:    lastOffset,
	})
	if err != nil {
		return AppendBatchResult{}, err
	}
	if producerResult.Duplicate {
		return AppendBatchResult{
			FirstOffset:      producerResult.FirstOffset,
			LastOffset:       producerResult.LastOffset,
			Duplicate:        true,
			HighWatermark:    partition.highWater,
			LastStableOffset: partition.lastStableOffsetLocked(),
		}, nil
	}

	batch := storedBatch{
		info: BatchInfo{
			FirstOffset:     firstOffset,
			LastOffset:      lastOffset,
			ProducerID:      request.ProducerID,
			ProducerEpoch:   request.ProducerEpoch,
			BaseSequence:    request.BaseSequence,
			LastSequence:    request.LastSequence,
			TransactionalID: request.TransactionalID,
			Transactional:   request.TransactionalID != "",
			Control:         false,
			ControlType:     ControlNone,
			RecordCount:     recordCount,
		},
		records: make([]Record, recordCount),
	}
	for index, input := range request.Records {
		batch.records[index] = Record{
			Offset:  firstOffset + int64(index),
			Key:     cloneBytes(input.Key),
			Value:   cloneBytes(input.Value),
			Headers: cloneHeaders(input.Headers),
		}
	}
	if batch.info.Transactional {
		batch.key = TransactionKey{
			TransactionalID: request.TransactionalID,
			ProducerID:      request.ProducerID,
			ProducerEpoch:   request.ProducerEpoch,
		}
		batch.transactionKey = true
		delete(partition.completed, batch.key)
		if pending, found := partition.pending[batch.key]; found {
			pending.LastOffset = lastOffset
			pending.BatchCount++
		} else {
			partition.pending[batch.key] = &PendingTransaction{
				TransactionalID: request.TransactionalID,
				ProducerID:      request.ProducerID,
				ProducerEpoch:   request.ProducerEpoch,
				FirstOffset:     firstOffset,
				LastOffset:      lastOffset,
				BatchCount:      1,
			}
		}
	}

	partition.batches = append(partition.batches, batch)
	partition.highWater += int64(recordCount)
	return AppendBatchResult{
		FirstOffset:      firstOffset,
		LastOffset:       lastOffset,
		HighWatermark:    partition.highWater,
		LastStableOffset: partition.lastStableOffsetLocked(),
	}, nil
}

// Append is an alias for AppendBatch.
func (partition *Partition) Append(request AppendBatchRequest) (AppendBatchResult, error) {
	return partition.AppendBatch(request)
}

// CompleteTransaction appends a COMMIT or ABORT control batch. Replaying the
// same completion is idempotent and returns the original marker offset.
func (partition *Partition) CompleteTransaction(transactionalID string, producerID int64, producerEpoch int32, control ControlType) (ControlBatchResult, error) {
	if transactionalID == "" || producerID < 0 || producerEpoch < 0 {
		return ControlBatchResult{}, ErrInvalidArgument
	}
	if control != ControlCommit && control != ControlAbort {
		return ControlBatchResult{}, ErrInvalidArgument
	}

	partition.mu.Lock()
	defer partition.mu.Unlock()

	key := TransactionKey{
		TransactionalID: transactionalID,
		ProducerID:      producerID,
		ProducerEpoch:   producerEpoch,
	}
	if completed, found := partition.completed[key]; found {
		if completed.controlType != control {
			return ControlBatchResult{}, ErrTransactionConflict
		}
		return ControlBatchResult{
			MarkerOffset:     completed.marker,
			ControlType:      control,
			Duplicate:        true,
			HighWatermark:    partition.highWater,
			LastStableOffset: partition.lastStableOffsetLocked(),
		}, nil
	}

	pending, found := partition.pending[key]
	if !found {
		return ControlBatchResult{}, ErrTransactionNotFound
	}

	markerOffset := partition.highWater
	batch := storedBatch{
		info: BatchInfo{
			FirstOffset:     markerOffset,
			LastOffset:      markerOffset,
			ProducerID:      producerID,
			ProducerEpoch:   producerEpoch,
			BaseSequence:    -1,
			LastSequence:    -1,
			TransactionalID: transactionalID,
			Transactional:   true,
			Control:         true,
			ControlType:     control,
			RecordCount:     0,
		},
		key:            key,
		transactionKey: true,
	}
	partition.batches = append(partition.batches, batch)
	partition.highWater++
	delete(partition.pending, key)
	partition.completed[key] = completedTransaction{
		controlType: control,
		marker:      markerOffset,
	}
	if control == ControlAbort {
		partition.aborted[key] = append(partition.aborted[key], AbortedTransaction{
			TransactionalID: transactionalID,
			ProducerID:      producerID,
			ProducerEpoch:   producerEpoch,
			FirstOffset:     pending.FirstOffset,
			LastOffset:      pending.LastOffset,
			MarkerOffset:    markerOffset,
		})
	}
	return ControlBatchResult{
		MarkerOffset:     markerOffset,
		ControlType:      control,
		HighWatermark:    partition.highWater,
		LastStableOffset: partition.lastStableOffsetLocked(),
	}, nil
}

// CommitTransaction writes a COMMIT control batch.
func (partition *Partition) CommitTransaction(transactionalID string, producerID int64, producerEpoch int32) (ControlBatchResult, error) {
	return partition.CompleteTransaction(transactionalID, producerID, producerEpoch, ControlCommit)
}

// AbortTransaction writes an ABORT control batch and records the aborted data
// range in the partition's aborted-transaction index.
func (partition *Partition) AbortTransaction(transactionalID string, producerID int64, producerEpoch int32) (ControlBatchResult, error) {
	return partition.CompleteTransaction(transactionalID, producerID, producerEpoch, ControlAbort)
}

// PendingTransactions returns a FirstOffset-sorted snapshot of the active
// partition-local transaction table.
func (partition *Partition) PendingTransactions() []PendingTransaction {
	partition.mu.RLock()
	defer partition.mu.RUnlock()

	pending := make([]PendingTransaction, 0, len(partition.pending))
	for _, transaction := range partition.pending {
		pending = append(pending, *transaction)
	}
	sort.Slice(pending, func(left, right int) bool {
		if pending[left].FirstOffset != pending[right].FirstOffset {
			return pending[left].FirstOffset < pending[right].FirstOffset
		}
		return pending[left].TransactionalID < pending[right].TransactionalID
	})
	return pending
}

// AbortedTransactions returns a FirstOffset-sorted snapshot of the aborted
// transaction index.
func (partition *Partition) AbortedTransactions() []AbortedTransaction {
	partition.mu.RLock()
	defer partition.mu.RUnlock()

	count := 0
	for _, entries := range partition.aborted {
		count += len(entries)
	}
	aborted := make([]AbortedTransaction, 0, count)
	for _, entries := range partition.aborted {
		aborted = append(aborted, entries...)
	}
	sort.Slice(aborted, func(left, right int) bool {
		if aborted[left].FirstOffset != aborted[right].FirstOffset {
			return aborted[left].FirstOffset < aborted[right].FirstOffset
		}
		if aborted[left].ProducerID != aborted[right].ProducerID {
			return aborted[left].ProducerID < aborted[right].ProducerID
		}
		return aborted[left].TransactionalID < aborted[right].TransactionalID
	})
	return aborted
}

// Batches returns a copy of all batch metadata in offset order.
func (partition *Partition) Batches() []BatchInfo {
	partition.mu.RLock()
	defer partition.mu.RUnlock()

	batches := make([]BatchInfo, len(partition.batches))
	for index := range partition.batches {
		batches[index] = partition.batches[index].info
	}
	return batches
}

// ProducerState returns the producer state snapshot for this partition.
func (partition *Partition) ProducerState(producerID int64) (ProducerState, bool) {
	return partition.producers.State(producerID)
}

// AdvanceProducerEpoch proactively fences a stale producer epoch on this
// partition. A higher epoch resets the producer's expected sequence to zero.
func (partition *Partition) AdvanceProducerEpoch(producerID int64, producerEpoch int32) error {
	return partition.producers.AdvanceEpoch(producerID, producerEpoch)
}

// Read returns records according to the requested isolation level.
func (partition *Partition) Read(options ReadOptions) (ReadResult, error) {
	if options.StartOffset < 0 {
		return ReadResult{}, ErrInvalidArgument
	}
	if options.Isolation != ReadUncommitted && options.Isolation != ReadCommitted {
		return ReadResult{}, ErrInvalidArgument
	}

	partition.mu.RLock()
	defer partition.mu.RUnlock()

	lastStableOffset := partition.lastStableOffsetLocked()
	upper := partition.highWater
	if options.Isolation == ReadCommitted {
		upper = lastStableOffset
	}

	cursor := options.StartOffset
	if cursor > upper {
		cursor = upper
	}
	result := ReadResult{
		HighWatermark:    partition.highWater,
		LastStableOffset: lastStableOffset,
	}
	if cursor == upper {
		result.NextOffset = cursor
		return result, nil
	}

	start := sort.Search(len(partition.batches), func(index int) bool {
		return partition.batches[index].info.LastOffset >= cursor
	})
	unlimited := options.MaxRecords <= 0
	for index := start; index < len(partition.batches); index++ {
		if !unlimited && len(result.Records) >= options.MaxRecords {
			break
		}
		batch := &partition.batches[index]
		if batch.info.FirstOffset >= upper {
			break
		}
		if batch.info.LastOffset < cursor {
			continue
		}
		if batch.info.Control {
			cursor = batch.info.LastOffset + 1
			continue
		}
		if options.Isolation == ReadCommitted && partition.isAbortedLocked(batch) {
			cursor = batch.info.LastOffset + 1
			continue
		}

		recordStart := sort.Search(len(batch.records), func(recordIndex int) bool {
			return batch.records[recordIndex].Offset >= cursor
		})
		for recordIndex := recordStart; recordIndex < len(batch.records); recordIndex++ {
			record := &batch.records[recordIndex]
			if record.Offset >= upper {
				cursor = upper
				break
			}
			if !unlimited && len(result.Records) >= options.MaxRecords {
				cursor = record.Offset
				break
			}
			result.Records = append(result.Records, cloneRecord(*record))
			cursor = record.Offset + 1
		}
	}
	result.NextOffset = cursor
	return result, nil
}

// ReadCommitted reads only records below LSO and filters aborted transactions.
func (partition *Partition) ReadCommitted(startOffset int64, maxRecords int) (ReadResult, error) {
	return partition.Read(ReadOptions{
		StartOffset: startOffset,
		MaxRecords:  maxRecords,
		Isolation:   ReadCommitted,
	})
}

// ReadUncommitted reads records up to HighWatermark, including those belonging
// to pending or aborted transactions. Control batches are never returned.
func (partition *Partition) ReadUncommitted(startOffset int64, maxRecords int) (ReadResult, error) {
	return partition.Read(ReadOptions{
		StartOffset: startOffset,
		MaxRecords:  maxRecords,
		Isolation:   ReadUncommitted,
	})
}

func (partition *Partition) isAbortedLocked(batch *storedBatch) bool {
	if !batch.transactionKey {
		return false
	}
	for _, aborted := range partition.aborted[batch.key] {
		if batch.info.FirstOffset >= aborted.FirstOffset &&
			batch.info.FirstOffset <= aborted.LastOffset {
			return true
		}
	}
	return false
}

func cloneRecord(record Record) Record {
	return Record{
		Offset:  record.Offset,
		Key:     cloneBytes(record.Key),
		Value:   cloneBytes(record.Value),
		Headers: cloneHeaders(record.Headers),
	}
}

func cloneBytes(value []byte) []byte {
	if value == nil {
		return nil
	}
	cloned := make([]byte, len(value))
	copy(cloned, value)
	return cloned
}

func cloneHeaders(headers map[string][]byte) map[string][]byte {
	if headers == nil {
		return nil
	}
	cloned := make(map[string][]byte, len(headers))
	for key, value := range headers {
		cloned[key] = cloneBytes(value)
	}
	return cloned
}
