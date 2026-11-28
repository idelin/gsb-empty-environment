// Package zero3 provides a dependency-free simulation of the parameter
// lifecycle and gradient reduction pipeline used by DeepSpeed-style ZeRO-3
// training.
//
// A parameter is partitioned across the data-parallel group.  At runtime the
// full parameter exists only while it is being consumed by a module:
//
//	NOT_AVAILABLE -> INFLIGHT -> AVAILABLE -> NOT_AVAILABLE
//
// The Engine type owns that state machine, the live-element ledger, the
// prefetch queue, and the forward/backward PreHook/PostHook scheduler.  The
// GradManager type owns contiguous reduce buckets and the (possibly
// asynchronous) reduce-scatter of each parameter shard to its owner rank.
//
// The package deliberately contains no distributed runtime dependency.  A
// complete multi-rank step can be driven in-process through DPGroup, which is
// useful both as a reference implementation and as a numerical conservation
// oracle for distributed backends.
package zero3
