package rangelease

// RangeEngine is a descriptive alias for Engine.
type RangeEngine = Engine

// RangeLeaseEngine is a descriptive alias for Engine.
type RangeLeaseEngine = Engine

// ClosedTimestamp is an alias for the logical timestamp type used for closed
// timestamps and write snapshots.
type ClosedTimestamp = Timestamp

// Replica is an alias for ReplicaID.
type Replica = ReplicaID

// NewRangeEngine is an alias for NewEngine.
func NewRangeEngine(replicas ...ReplicaID) *Engine {
	return NewEngine(replicas...)
}

// NewRangeLeaseEngine is an alias for NewEngine.
func NewRangeLeaseEngine(replicas ...ReplicaID) *Engine {
	return NewEngine(replicas...)
}
