package partition

import (
	"fmt"
	"sync"
)

// Role describes a replica's current partition role.
type Role int

const (
	// RoleFollower replicates and serves committed reads.
	RoleFollower Role = iota
	// RoleLeader accepts produces and coordinates HW/ISR.
	RoleLeader
)

// ReplicaState is a concurrency-safe snapshot of a replica.
type ReplicaState struct {
	ID            string
	Role          Role
	LeaderEpoch   int32
	LEO           int64
	HighWatermark int64
	Crashed       bool
	SegmentCount  int
	EpochEntries  []EpochEntry
}

// Replica is one partition replica. It owns a segmented log and a local
// Leader Epoch cache. The Partition coordinator owns cluster-level ISR/HW and
// invokes the protocol methods below.
type Replica struct {
	mu          sync.RWMutex
	id          string
	cfg         Config
	log         *Log
	epochs      *LeaderEpochCache
	role        Role
	leaderEpoch int32
	hw          int64
	crashed     bool
}

// NewReplica creates an empty follower replica.
func NewReplica(id string, cfg Config) *Replica {
	cfg = cfg.normalized()
	return &Replica{
		id:          id,
		cfg:         cfg,
		log:         NewLog(cfg),
		epochs:      NewLeaderEpochCache(),
		role:        RoleFollower,
		leaderEpoch: -1,
	}
}

// ID returns the replica identifier.
func (r *Replica) ID() string { return r.id }

// Log returns the segmented log.
func (r *Replica) Log() *Log { return r.log }

// EpochCache returns the local Leader Epoch cache.
func (r *Replica) EpochCache() *LeaderEpochCache { return r.epochs }

// Role returns the current role.
func (r *Replica) Role() Role {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.role
}

// LeaderEpoch returns the leader epoch currently recognized by this replica.
func (r *Replica) LeaderEpoch() int32 {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.leaderEpoch
}

// LEO returns the local log end offset.
func (r *Replica) LEO() int64 { return r.log.LEO() }

// HW returns the replica-local high watermark learned from Fetch responses.
func (r *Replica) HW() int64 {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.hw
}

// Crashed reports whether the replica process is stopped.
func (r *Replica) Crashed() bool {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.crashed
}

// Snapshot returns an immutable state snapshot.
func (r *Replica) Snapshot() ReplicaState {
	r.mu.RLock()
	role := r.role
	epoch := r.leaderEpoch
	hw := r.hw
	crashed := r.crashed
	r.mu.RUnlock()

	return ReplicaState{
		ID:            r.id,
		Role:          role,
		LeaderEpoch:   epoch,
		LEO:           r.log.LEO(),
		HighWatermark: hw,
		Crashed:       crashed,
		SegmentCount:  r.log.SegmentCount(),
		EpochEntries:  r.epochs.Entries(),
	}
}

func (r *Replica) setCrashed(crashed bool) {
	r.mu.Lock()
	r.crashed = crashed
	r.mu.Unlock()
}

func (r *Replica) becomeLeader(epoch int32) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.crashed {
		return ErrReplicaCrashed
	}
	r.role = RoleLeader
	r.leaderEpoch = epoch
	return r.epochs.Assign(epoch, r.log.LEO())
}

func (r *Replica) setRole(role Role) {
	r.mu.Lock()
	r.role = role
	r.mu.Unlock()
}

func (r *Replica) setLeaderEpoch(epoch int32) {
	r.mu.Lock()
	r.leaderEpoch = epoch
	r.mu.Unlock()
}

func (r *Replica) setHighWatermark(hw int64) {
	r.mu.Lock()
	if hw > r.hw {
		r.hw = hw
	}
	r.mu.Unlock()
}

// ApplyFetch appends records from a Fetch response and advances the local HW.
// Records retain leader-assigned offsets and epochs.
func (r *Replica) ApplyFetch(response FetchResponse) error {
	r.mu.Lock()
	defer r.mu.Unlock()

	if r.crashed {
		return ErrReplicaCrashed
	}
	if r.leaderEpoch >= 0 && response.LeaderEpoch < r.leaderEpoch {
		return fmt.Errorf("%w: fetch epoch %d is older than recognized %d",
			ErrStaleLeaderEpoch, response.LeaderEpoch, r.leaderEpoch)
	}

	for _, record := range response.Records {
		appended, err := r.log.AppendRecord(record)
		if err != nil {
			return err
		}
		if err := r.epochs.ObserveRecord(appended); err != nil {
			return err
		}
	}

	if response.HighWatermark > r.hw {
		r.hw = response.HighWatermark
	}
	if response.LeaderEpoch > r.leaderEpoch {
		r.leaderEpoch = response.LeaderEpoch
	}
	return nil
}

// TruncateTo truncates the local log and removes epoch boundaries beyond the
// new LEO.
func (r *Replica) TruncateTo(offset int64) ([]Record, error) {
	r.mu.Lock()
	defer r.mu.Unlock()

	if r.crashed {
		return nil, ErrReplicaCrashed
	}
	removed, err := r.log.TruncateTo(offset)
	if err != nil {
		return nil, err
	}
	r.epochs.TruncateStartsAfter(offset)
	return removed, nil
}

// ReadCommitted reads records visible at this replica's local HW.
func (r *Replica) ReadCommitted(offset int64, maxRecords int) ([]Record, error) {
	r.mu.RLock()
	hw := r.hw
	r.mu.RUnlock()

	records, err := r.log.Read(offset, maxRecords)
	if err != nil {
		return nil, err
	}
	committed := make([]Record, 0, len(records))
	for _, record := range records {
		if record.Offset < hw {
			committed = append(committed, record)
		}
	}
	return committed, nil
}
