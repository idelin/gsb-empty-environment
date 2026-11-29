// Package pagedattention implements PagedAttention KV block management and a
// continuous-batching scheduler with prefix caching, copy-on-write forked
// sequences, and atomic group preemption through CPU swap or recomputation.
//
// The package has no dependencies outside the Go standard library. A Scheduler
// serializes scheduling decisions; BlockManager and BlockTable calls should be
// serialized by the caller when used directly.
package pagedattention
