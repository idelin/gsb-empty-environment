// Package zero3 provides a ZeRO-3 / FSDP execution planner and a precise
// peak-memory simulator for distributed training runtimes.
//
// Given a computation graph (an ordered layer sequence where multiple layers
// may reference the same parameter ID, e.g. tied input-embedding / LM-head
// weights), distributed settings (data-parallel degree DP, micro-batch count
// M, no_sync gradient accumulation, prefetch limit and a hard memory budget)
// and a communication bandwidth model, Simulate produces:
//
//   - an execution timeline over a compute stream and a communication stream
//     with RecordEvent/WaitEvent synchronization edges,
//   - reference-counted full-parameter materialization: a gathered full
//     parameter is released back to its 1/DP shard only after every ready
//     compute task and every active phase of sharing layers released its
//     reference,
//   - on-demand parameter re-gather and local recomputation for
//     activation-checkpointed layers during backward,
//   - no_sync semantics: the first M-1 micro-batches accumulate full
//     gradients into local buffers without ReduceScatter; only the last
//     micro-batch reduce-scatters,
//   - automatic prefetch throttling that degrades the prefetch depth so the
//     simulated peak memory never exceeds memBudget,
//   - the total step time, an acyclic validated event dependency graph and a
//     per-time-point exact peak memory breakdown (persistent shards +
//     temporary full parameters + gradient buffers + live activations).
package zero3

// Param is a model parameter sharded across DP ranks.
type Param struct {
	ID    int
	Name  string
	Bytes int64 // full (unsharded) size in bytes
}

// Layer is one stage of the forward/backward compute graph.
type Layer struct {
	Name       string
	ParamIDs   []int   // parameters referenced by this layer; IDs may repeat across layers (tied weights)
	FwdTime    float64 // forward compute time
	BwdTime    float64 // backward compute time (gradient computation only)
	ActBytes   int64   // activation bytes saved for backward per micro-batch
	Checkpoint bool    // if true, the activation is not stored; the layer is recomputed in backward
}

// Model is the full computation graph.
type Model struct {
	Params []Param
	Layers []Layer
}

// Config carries the distributed-runtime knobs.
type Config struct {
	DP            int     // data-parallel degree; every parameter/gradient shard is 1/DP of the full size
	MicroBatches  int     // number of micro-batches M per optimizer step
	NoSync        bool    // if true, ReduceScatter fires only on the last micro-batch
	PrefetchLimit int     // max number of concurrent in-flight AllGather prefetches
	MemBudget     int64   // hard memory budget in bytes; <= 0 means unlimited
	Bandwidth     float64 // effective collective bandwidth in bytes per time unit
}

// ShardBytes returns the persistent per-rank shard size of a parameter.
func (c Config) ShardBytes(p Param) int64 { return p.Bytes / int64(c.DP) }

// collectiveTime models AllGather / ReduceScatter latency for a tensor of the
// given full size: (DP-1)/DP of the tensor crosses the wire per rank.
func (c Config) collectiveTime(bytes int64) float64 {
	if c.DP <= 1 {
		return 0
	}
	return float64(bytes) * float64(c.DP-1) / float64(c.DP) / c.Bandwidth
}
