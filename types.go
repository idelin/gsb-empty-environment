package rangelease

import (
	"fmt"
	"sort"
)

// Key is a byte-comparable key. Go string comparison is lexicographic over the
// string's bytes, which is the ordering used by the range table.
type Key = string

const (
	// MinKey is the inclusive lower bound of the configured keyspace.
	MinKey Key = ""
	// MaxKey is the exclusive upper bound of the configured keyspace. Keys
	// beginning with 0xff are outside the configured domain; this keeps the
	// common byte/ASCII key space bounded without using a non-comparable key
	// sentinel.
	MaxKey Key = "\xff"
)

// Timestamp is a logical nanosecond timestamp. All timestamps are non-negative.
// It is an int64 alias so ordinary int64 timestamp values can be passed
// directly.
type Timestamp = int64

// MaxTimestamp is the largest timestamp accepted by the engine.
const MaxTimestamp Timestamp = Timestamp(^uint64(0) >> 1)

// RangeID identifies a range. IDs are stable across splits and merges; split
// keeps the left range's ID and allocates a new ID for the right range, while
// merge keeps the left range's ID. It is a uint64 alias for direct use with
// caller-owned counters.
type RangeID = uint64

// ReplicaID identifies a replica/store. It is a string alias so callers can
// use ordinary string IDs without explicit conversions.
type ReplicaID = string

// LeaseType distinguishes expiration-based and epoch-based leases.
type LeaseType uint8

const (
	// ExpirationBased leases are valid until Expiration.
	ExpirationBased LeaseType = iota
	// EpochBased leases additionally carry a monotonically increasing epoch.
	EpochBased
)

func (t LeaseType) String() string {
	if t == EpochBased {
		return "epoch"
	}
	return "expiration"
}

// Lease is a half-open interval [Start, Expiration) owned by one replica.
// Different replicas may never have overlapping intervals. A renewal by the
// same replica may start before the previous expiration, because overlapping
// intervals owned by the same replica cannot create a second writer.
type Lease struct {
	Holder     ReplicaID `json:"holder"`
	Start      Timestamp `json:"start"`
	Expiration Timestamp `json:"expiration"`
	Type       LeaseType `json:"type"`
	Epoch      uint64    `json:"epoch"`
}

// Validate checks the intrinsic lease interval.
func (l Lease) Validate() error {
	if l.Holder == "" {
		return fmt.Errorf("%w: empty holder", ErrInvalidLease)
	}
	if l.Start < 0 || l.Expiration < 0 {
		return fmt.Errorf("%w: negative timestamp", ErrInvalidLease)
	}
	if l.Type != ExpirationBased && l.Type != EpochBased {
		return fmt.Errorf("%w: unknown lease type %d", ErrInvalidLease, l.Type)
	}
	if l.Expiration <= l.Start {
		return fmt.Errorf("%w: expiration must be after start", ErrInvalidLease)
	}
	return nil
}

// Contains reports whether ts is in [Start, Expiration).
func (l Lease) Contains(ts Timestamp) bool {
	return ts >= l.Start && ts < l.Expiration
}

// Version is one committed MVCC value.
type Version struct {
	Timestamp Timestamp `json:"timestamp"`
	Value     []byte    `json:"value,omitempty"`
	Deleted   bool      `json:"deleted,omitempty"`
}

// ReplicaProgress is a follower's locally durable Raft/MVCC progress.
// ClosedTS is the highest timestamp the replica has promised to serve
// locally; AppliedTS is the highest timestamp whose data is locally present.
type ReplicaProgress struct {
	ClosedTS  Timestamp `json:"closed_ts"`
	AppliedTS Timestamp `json:"applied_ts"`
}

// Range is an immutable snapshot of a range. All maps and slices are deep
// copied by the Engine's accessors, so callers may retain or modify a snapshot
// without affecting the engine.
type Range struct {
	ID            RangeID                       `json:"id"`
	StartKey      Key                           `json:"start_key"`
	EndKey        Key                           `json:"end_key"`
	Replicas      []ReplicaID                   `json:"replicas"`
	Lease         *Lease                        `json:"lease,omitempty"`
	ClosedTS      Timestamp                     `json:"closed_ts"`
	MVCC          map[Key][]Version             `json:"mvcc"`
	ReplicaStates map[ReplicaID]ReplicaProgress `json:"replica_states"`
}

// ContainsKey reports whether key is in [StartKey, EndKey).
func (r Range) ContainsKey(key Key) bool {
	return key >= r.StartKey && key < r.EndKey
}

// ClosedTimestamp returns the range's current closed timestamp.
func (r Range) ClosedTimestamp() Timestamp {
	return r.ClosedTS
}

// ClosedTs is an alias for ClosedTimestamp.
func (r Range) ClosedTs() Timestamp {
	return r.ClosedTS
}

// Versions returns a copy of all committed versions for key.
func (r Range) Versions(key Key) []Version {
	return cloneVersions(r.MVCC[key])
}

// ReadAt returns the newest non-deleted version at or before readTS. found is
// false for an absent key or a tombstone visible at readTS.
func (r Range) ReadAt(key Key, readTS Timestamp) (value []byte, found bool, versionTS Timestamp) {
	return readVersionsAt(r.MVCC[key], readTS)
}

func readVersionsAt(versions []Version, readTS Timestamp) (value []byte, found bool, versionTS Timestamp) {
	for i := len(versions) - 1; i >= 0; i-- {
		v := versions[i]
		if v.Timestamp <= readTS {
			if v.Deleted {
				return nil, false, v.Timestamp
			}
			return cloneBytes(v.Value), true, v.Timestamp
		}
	}
	return nil, false, 0
}

// WriteOptions controls a write's closed-timestamp fence behavior.
type WriteOptions struct {
	// RejectBelowClosed returns ErrWriteBelowClosedTimestamp instead of
	// advancing the write timestamp above the closed timestamp.
	RejectBelowClosed bool
}

// StrictWrite rejects writes at or below the current closed timestamp.
var StrictWrite = WriteOptions{RejectBelowClosed: true}

// LeaseOptions configures an acquisition. The zero value is an
// expiration-based lease.
type LeaseOptions struct {
	Type  LeaseType
	Epoch uint64
}

type rangeState struct {
	snapshot Range
	versions map[Key][]Version
	maxEpoch uint64
}

func newRangeState(id RangeID, start, end Key, replicas []ReplicaID) *rangeState {
	r := &rangeState{
		versions: make(map[Key][]Version),
	}
	r.snapshot.ID = id
	r.snapshot.StartKey = start
	r.snapshot.EndKey = end
	r.snapshot.Replicas = cloneReplicas(replicas)
	r.snapshot.ReplicaStates = make(map[ReplicaID]ReplicaProgress, len(replicas))
	for _, replica := range replicas {
		r.snapshot.ReplicaStates[replica] = ReplicaProgress{}
	}
	return r
}

func (r *rangeState) cloneSnapshot() Range {
	out := r.snapshot
	out.Replicas = cloneReplicas(r.snapshot.Replicas)
	if r.snapshot.Lease != nil {
		lease := *r.snapshot.Lease
		out.Lease = &lease
	}
	out.MVCC = make(map[Key][]Version, len(r.versions))
	for key, versions := range r.versions {
		out.MVCC[key] = cloneVersions(versions)
	}
	out.ReplicaStates = make(map[ReplicaID]ReplicaProgress, len(r.snapshot.ReplicaStates))
	for replica, progress := range r.snapshot.ReplicaStates {
		out.ReplicaStates[replica] = progress
	}
	return out
}

func cloneBytes(in []byte) []byte {
	if in == nil {
		return nil
	}
	out := make([]byte, len(in))
	copy(out, in)
	return out
}

func cloneVersions(in []Version) []Version {
	if len(in) == 0 {
		return nil
	}
	out := make([]Version, len(in))
	for i := range in {
		out[i] = in[i]
		out[i].Value = cloneBytes(in[i].Value)
	}
	return out
}

func cloneReplicas(in []ReplicaID) []ReplicaID {
	if len(in) == 0 {
		return nil
	}
	out := make([]ReplicaID, len(in))
	copy(out, in)
	return out
}

func sameReplicaSet(a, b []ReplicaID) bool {
	if len(a) != len(b) {
		return false
	}
	as := cloneReplicas(a)
	bs := cloneReplicas(b)
	sort.Slice(as, func(i, j int) bool { return as[i] < as[j] })
	sort.Slice(bs, func(i, j int) bool { return bs[i] < bs[j] })
	for i := range as {
		if as[i] != bs[i] {
			return false
		}
	}
	return true
}

func normalizeReplicas(replicas []ReplicaID) ([]ReplicaID, error) {
	if len(replicas) == 0 {
		return nil, fmt.Errorf("%w: empty", ErrInvalidReplicaSet)
	}
	seen := make(map[ReplicaID]struct{}, len(replicas))
	out := make([]ReplicaID, 0, len(replicas))
	for _, replica := range replicas {
		if replica == "" {
			return nil, fmt.Errorf("%w: empty replica ID", ErrInvalidReplicaSet)
		}
		if _, ok := seen[replica]; ok {
			return nil, fmt.Errorf("%w: duplicate replica %q", ErrInvalidReplicaSet, replica)
		}
		seen[replica] = struct{}{}
		out = append(out, replica)
	}
	return out, nil
}

func containsReplica(replicas []ReplicaID, replica ReplicaID) bool {
	for _, member := range replicas {
		if member == replica {
			return true
		}
	}
	return false
}

func formatRange(r Range) string {
	return fmt.Sprintf("range %d [%q,%q)", r.ID, r.StartKey, r.EndKey)
}
