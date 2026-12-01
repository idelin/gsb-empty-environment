package partition

import "time"

// FetchRequest is the follower -> leader pull request. FetchOffset is the
// follower's current LEO before applying the returned batch.
type FetchRequest struct {
	ReplicaID   string
	LeaderEpoch int32
	FetchOffset int64
	MaxRecords  int
	Now         time.Time
}

// FetchResponse contains leader records and the leader's current HW.
type FetchResponse struct {
	LeaderEpoch   int32
	HighWatermark int64
	Records       []Record
}

// EpochOffsetRequest is the KIP-101 OffsetsForLeaderEpoch request. Epoch is
// the local epoch whose exclusive end offset is requested; CurrentLeaderEpoch
// carries the epoch the follower last recognized and is useful for auditing.
type EpochOffsetRequest struct {
	ReplicaID          string
	CurrentLeaderEpoch int32
	Epoch              int32
}

// EpochOffsetResponse is the leader's authoritative end offset for Epoch.
type EpochOffsetResponse struct {
	LeaderEpoch    int32
	RequestedEpoch int32
	EndOffset      int64
	// Inferred is true when the exact requested epoch is absent and the leader
	// used the first newer epoch boundary as the truncation point.
	Inferred bool
}

// ReconcileResult reports the negotiated truncation and removed divergent tail.
type ReconcileResult struct {
	RequestedEpoch int32
	LeaderEpoch    int32
	TruncateOffset int64
	RemovedRecords []Record
	Inferred       bool
}

// ProduceResult reports the appended record and resulting commit frontier.
type ProduceResult struct {
	Record        Record
	Epoch         int32
	HighWatermark int64
	ISR           []string
	Committed     bool
}

// Event is a deterministic audit/debug record of a coordination transition.
type Event struct {
	At      time.Time
	Type    string
	Replica string
	Epoch   int32
	Offset  int64
	Message string
}

// PartitionState is a snapshot of the complete coordinator state.
type PartitionState struct {
	ID            string
	Leader        string
	Epoch         int32
	HighWatermark int64
	ISR           []string
	Replicas      []ReplicaState
	Events        []Event
}
