package zero3

// Stream identifies the hardware stream an operation is scheduled on.
type Stream int

const (
	ComputeStream Stream = iota
	CommStream
)

func (s Stream) String() string {
	if s == CommStream {
		return "comm"
	}
	return "compute"
}

// OpKind classifies timeline operations.
type OpKind int

const (
	OpAllGather     OpKind = iota // comm: gather full parameter from 1/DP shards
	OpForward                     // compute: layer forward
	OpRecompute                   // compute: checkpointed layer forward recompute in backward
	OpBackward                    // compute: layer backward
	OpReduceScatter               // comm: reduce-scatter gradients into 1/DP shards
	OpRelease                     // compute: refcount reached zero, full parameter dropped back to shard
)

func (k OpKind) String() string {
	switch k {
	case OpAllGather:
		return "AllGather"
	case OpForward:
		return "Forward"
	case OpRecompute:
		return "Recompute"
	case OpBackward:
		return "Backward"
	case OpReduceScatter:
		return "ReduceScatter"
	case OpRelease:
		return "Release"
	}
	return "?"
}

// Op is one node of the execution timeline. Completing an Op performs a
// RecordEvent on its stream; Waits lists the WaitEvent dependencies (IDs of
// ops whose RecordEvent must fire before this op may start).
type Op struct {
	ID     int
	Kind   OpKind
	Stream Stream
	Micro  int     // micro-batch index
	Layer  int     // layer index, -1 if not applicable
	Param  int     // parameter ID for AllGather/ReduceScatter/Release, -1 otherwise
	Params []int   // parameters referenced by compute ops (Forward/Recompute/Backward)
	Start  float64 // scheduled start time
	End    float64 // scheduled completion time (RecordEvent fires here)
	Waits  []int   // WaitEvent edges: op IDs that must complete first
	Note   string
}
