package rendezvous

import (
	"context"
	"encoding/hex"
	"fmt"
	"sort"
	"sync"
	"time"
)

// ShardAck is a persistence confirmation for one rank's shard of a global
// checkpoint step.
type ShardAck struct {
	Step     int64
	Rank     int
	NodeID   string
	Checksum string
	Size     int64
}

// ShardRecord is the coordinator's per-rank state for a checkpoint step.
type ShardRecord struct {
	Rank     int
	NodeID   string
	Ack      ShardAck
	Verified bool
}

// CheckpointStep tracks all shard confirmations for one global step.
type CheckpointStep struct {
	Step        int64
	WorldSize   int
	TotalBytes  int64
	CreatedAt   time.Time
	CompletedAt time.Time
	Complete    bool
	Shards      map[int]*ShardRecord
}

// CheckpointManager coordinates asynchronous sharded checkpoints and the
// atomic advancement of latestValidCheckpointStep. All methods are safe for
// concurrent use.
type CheckpointManager struct {
	mu         sync.Mutex
	store      ShardStore
	clock      Clock
	steps      map[int64]*CheckpointStep
	latest     int64
	latestMeta *CheckpointStep

	// OnStepValid is invoked after the lock is released when a step becomes
	// complete and verified.
	OnStepValid func(step *CheckpointStep)
}

// NewCheckpointManager creates a manager. A nil store switches to ack-only
// mode where checksum strings are recorded as authoritative and load-time
// verification is not possible; production callers should supply a store.
func NewCheckpointManager(store ShardStore, clock Clock) *CheckpointManager {
	if clock == nil {
		clock = SystemClock{}
	}
	return &CheckpointManager{
		store: store,
		clock: clock,
		steps: make(map[int64]*CheckpointStep),
	}
}

// LatestValidStep returns the greatest global step whose full shard set is
// durable and checksum-verified. It returns 0 before any valid checkpoint.
func (m *CheckpointManager) LatestValidStep() int64 {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.latest
}

// LatestValidMeta returns the metadata of the latest valid checkpoint.
func (m *CheckpointManager) LatestValidMeta() (*CheckpointStep, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.latestMeta == nil {
		return nil, false
	}
	return m.latestMeta, true
}

// GetStep returns the tracked state for a step.
func (m *CheckpointManager) GetStep(step int64) (*CheckpointStep, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	meta, ok := m.steps[step]
	return meta, ok
}

// ValidSteps returns all complete, verified steps in ascending order.
func (m *CheckpointManager) ValidSteps() []int64 {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := make([]int64, 0, len(m.steps))
	for step, meta := range m.steps {
		if meta.Complete {
			out = append(out, step)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// BeginStep registers the expected shard set for a global step. The required
// shards are exactly ranks [0, WorldSize). TotalBytes describes the logical
// parameter byte range used for resharding layouts. It is idempotent for the
// same world size.
func (m *CheckpointManager) BeginStep(step int64, worldSize int, totalBytes int64) error {
	if step < 0 {
		return fmt.Errorf("%w: step must be >= 0, got %d", ErrInvalidRequest, step)
	}
	if worldSize < 1 {
		return fmt.Errorf("%w: worldSize must be >= 1, got %d", ErrInvalidRequest, worldSize)
	}
	if totalBytes < 0 {
		return fmt.Errorf("%w: totalBytes must be >= 0", ErrInvalidRequest)
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if existing, ok := m.steps[step]; ok {
		if existing.WorldSize != worldSize || existing.TotalBytes != totalBytes {
			return fmt.Errorf("%w: step %d already registered with worldSize=%d totalBytes=%d", ErrStepConflict, step, existing.WorldSize, existing.TotalBytes)
		}
		return nil
	}
	m.steps[step] = &CheckpointStep{
		Step:       step,
		WorldSize:  worldSize,
		TotalBytes: totalBytes,
		CreatedAt:  m.clock.Now(),
		Shards:     make(map[int]*ShardRecord),
	}
	return nil
}

// PersistShard writes the shard payload to the store, computes its checksum,
// records the acknowledgement and attempts atomic completion of the step.
// The returned bool is true when this call caused the step to become the new
// latest valid checkpoint.
func (m *CheckpointManager) PersistShard(ctx context.Context, step int64, rank int, data []byte, nodeID string) (*ShardAck, bool, error) {
	sum := ChecksumSHA256(data)
	m.mu.Lock()
	meta, err := m.stepForWriteLocked(step, rank)
	if err != nil {
		m.mu.Unlock()
		return nil, false, err
	}
	if m.store != nil {
		storedSum, writeErr := m.store.WriteShard(ctx, step, rank, data)
		if writeErr != nil {
			m.mu.Unlock()
			return nil, false, writeErr
		}
		if storedSum != "" && storedSum != sum {
			m.mu.Unlock()
			return nil, false, fmt.Errorf("%w: store checksum %s != computed %s for step=%d rank=%d", ErrChecksumMismatch, storedSum, sum, step, rank)
		}
	}
	ack := ShardAck{Step: step, Rank: rank, NodeID: nodeID, Checksum: sum, Size: int64(len(data))}
	meta.Shards[rank] = &ShardRecord{Rank: rank, NodeID: nodeID, Ack: ack}
	advanced, err := m.evaluateLocked(ctx, meta)
	callback := m.OnStepValid
	m.mu.Unlock()
	if err != nil {
		return &ack, false, err
	}
	if advanced && callback != nil {
		callback(meta)
	}
	return &ack, advanced, nil
}

// AckShard records an external persistence confirmation. When a store is
// configured the acknowledged checksum is verified against the stored bytes
// before the acknowledgement is accepted.
func (m *CheckpointManager) AckShard(ctx context.Context, ack ShardAck) (bool, error) {
	if err := validateChecksum(ack.Checksum); err != nil {
		return false, err
	}
	m.mu.Lock()
	meta, err := m.stepForWriteLocked(ack.Step, ack.Rank)
	if err != nil {
		m.mu.Unlock()
		return false, err
	}
	if m.store != nil {
		data, storedSum, readErr := m.store.ReadShard(ctx, ack.Step, ack.Rank)
		if readErr != nil {
			m.mu.Unlock()
			return false, readErr
		}
		computed := ChecksumSHA256(data)
		if computed != ack.Checksum || (storedSum != "" && storedSum != ack.Checksum) {
			m.mu.Unlock()
			return false, fmt.Errorf("%w: ack checksum %s does not match persisted shard step=%d rank=%d", ErrChecksumMismatch, ack.Checksum, ack.Step, ack.Rank)
		}
	}
	meta.Shards[ack.Rank] = &ShardRecord{Rank: ack.Rank, NodeID: ack.NodeID, Ack: ack, Verified: m.store == nil}
	advanced, err := m.evaluateLocked(ctx, meta)
	callback := m.OnStepValid
	m.mu.Unlock()
	if err != nil {
		return false, err
	}
	if advanced && callback != nil {
		callback(meta)
	}
	return advanced, nil
}

// VerifyStep re-reads every shard of a step from the store and confirms
// checksums. It is used by recovery paths and fault-injection tests.
func (m *CheckpointManager) VerifyStep(ctx context.Context, step int64) error {
	m.mu.Lock()
	meta, ok := m.steps[step]
	store := m.store
	m.mu.Unlock()
	if !ok {
		return fmt.Errorf("%w: step %d", ErrStepNotRegistered, step)
	}
	if store == nil {
		for rank, rec := range meta.Shards {
			if err := validateChecksum(rec.Ack.Checksum); err != nil {
				return fmt.Errorf("step=%d rank=%d: %w", step, rank, err)
			}
		}
		return nil
	}
	for rank := 0; rank < meta.WorldSize; rank++ {
		rec := meta.Shards[rank]
		if rec == nil {
			return fmt.Errorf("%w: step=%d rank=%d not acknowledged", ErrShardMissing, step, rank)
		}
		data, _, err := store.ReadShard(ctx, step, rank)
		if err != nil {
			return err
		}
		if ChecksumSHA256(data) != rec.Ack.Checksum {
			return fmt.Errorf("%w: step=%d rank=%d", ErrChecksumMismatch, step, rank)
		}
	}
	return nil
}

// BuildLatestReshardPlan builds the deterministic remapping plan from the
// latest valid checkpoint to newWorldSize ranks.
func (m *CheckpointManager) BuildLatestReshardPlan(newWorldSize int) (*ReshardPlan, error) {
	m.mu.Lock()
	meta := m.latestMeta
	m.mu.Unlock()
	if meta == nil {
		return nil, fmt.Errorf("%w: no valid checkpoint has been committed", ErrCheckpointNotValid)
	}
	return BuildReshardPlan(meta, newWorldSize)
}

// LoadLatestResharded builds the plan for the latest valid checkpoint and
// executes it against the configured store, returning the remapped shards
// for the new world size. Any missing or corrupt source shard aborts the
// whole load with an error and no partial result is returned.
func (m *CheckpointManager) LoadLatestResharded(ctx context.Context, newWorldSize int) (*ReshardPlan, []ReshardedShard, error) {
	m.mu.Lock()
	meta := m.latestMeta
	store := m.store
	m.mu.Unlock()
	if meta == nil {
		return nil, nil, fmt.Errorf("%w: no valid checkpoint has been committed", ErrCheckpointNotValid)
	}
	if store == nil {
		return nil, nil, fmt.Errorf("%w: cannot execute reshard without a shard store", ErrCheckpointNotValid)
	}
	plan, err := BuildReshardPlan(meta, newWorldSize)
	if err != nil {
		return nil, nil, err
	}
	shards, err := ExecuteReshard(ctx, plan, meta, store)
	if err != nil {
		return plan, nil, err
	}
	return plan, shards, nil
}

func (m *CheckpointManager) stepForWriteLocked(step int64, rank int) (*CheckpointStep, error) {
	meta, ok := m.steps[step]
	if !ok {
		return nil, fmt.Errorf("%w: step %d", ErrStepNotRegistered, step)
	}
	if rank < 0 || rank >= meta.WorldSize {
		return nil, fmt.Errorf("%w: rank %d outside [0,%d) for step %d", ErrInvalidRank, rank, meta.WorldSize, step)
	}
	return meta, nil
}

// evaluateLocked checks the full required shard set and checksum integrity,
// then atomically marks the step complete and advances the latest pointer.
// The caller holds m.mu.
func (m *CheckpointManager) evaluateLocked(ctx context.Context, meta *CheckpointStep) (bool, error) {
	if len(meta.Shards) != meta.WorldSize {
		return false, nil
	}
	for rank := 0; rank < meta.WorldSize; rank++ {
		rec := meta.Shards[rank]
		if rec == nil {
			return false, nil
		}
		if err := validateChecksum(rec.Ack.Checksum); err != nil {
			return false, fmt.Errorf("step=%d rank=%d: %w", meta.Step, rank, err)
		}
		if m.store != nil {
			data, storedSum, err := m.store.ReadShard(ctx, meta.Step, rank)
			if err != nil {
				return false, err
			}
			computed := ChecksumSHA256(data)
			if computed != rec.Ack.Checksum || (storedSum != "" && storedSum != rec.Ack.Checksum) {
				return false, fmt.Errorf("%w: step=%d rank=%d", ErrChecksumMismatch, meta.Step, rank)
			}
			rec.Verified = true
		} else {
			rec.Verified = true
		}
	}

	if meta.Complete {
		return false, nil
	}
	meta.Complete = true
	meta.CompletedAt = m.clock.Now()
	advanced := false
	if meta.Step >= m.latest {
		if meta.Step > m.latest || m.latestMeta == nil {
			m.latest = meta.Step
			m.latestMeta = meta
			advanced = true
		}
	}
	return advanced, nil
}

func validateChecksum(checksum string) error {
	if len(checksum) != hex.EncodedLen(sha256Size) {
		return fmt.Errorf("%w: checksum must be 64 lowercase hex chars, got length %d", ErrChecksumMismatch, len(checksum))
	}
	if _, err := hex.DecodeString(checksum); err != nil {
		return fmt.Errorf("%w: invalid hex checksum: %v", ErrChecksumMismatch, err)
	}
	return nil
}

const sha256Size = 32
