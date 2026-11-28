# zero3

Dependency-free Go implementation of the ZeRO-3 parameter lifecycle and
gradient reduce-bucket coordination described by DeepSpeed.  The module can be
imported from either path:

```go
import zero3 "prescreen.local/ps-e3f09bacce"
// or
import zero3 "prescreen.local/ps-e3f09bacce/zero3"
```

## Runtime model

Each parameter owns one contiguous shard per data-parallel rank.  A full copy
exists only between an AllGather and its matching Partition:

```text
NOT_AVAILABLE --AllGather--> INFLIGHT --completion--> AVAILABLE --Partition--> NOT_AVAILABLE
```

`Engine.LiveParamElements()` is the real-time ledger for full-parameter
elements in `INFLIGHT` or `AVAILABLE`.  `Engine.CheckInvariants()` validates the
ledger, state, reference counts, and configured caps.

`active_sub_module_count` is tracked independently from the prefetch
reservation count.  A tied weight remains resident when any sibling module still
holds it, and a future use inside the prefetch window gets its own reservation.
Neither an active parameter nor an `INFLIGHT` gather is ever an eviction
candidate.

## Lifecycle and prefetch

```go
eng, _ := zero3.New(zero3.Config{
    DataParallelSize:     4,
    MaxLiveParameters:    1 << 20, // element budget
    MaxReuseDistance:     8,
    PrefetchBucketSize:   3,       // distinct parameters ahead
    GradAccumSteps:       4,
    OverlapComm:          true,
    AsyncReduce:          true,
    ReduceBucketElements: 1 << 16,
})

eng.AddParameter("embed", 32000*4096)
eng.AddParameter("lm_head", 32000*4096)
eng.AddLayer("block0", "embed")
eng.AddLayer("head", "lm_head")

for i := range eng.Layers() {
    if err := eng.PreHook(i); err != nil { ... }
    if err := eng.PostHook(i); err != nil { ... }
}
```

`PreHook`, `PostHook`, `PreHookBackward`, and `PostHookBackward` accept a layer
index, layer name, `*Layer`, parameter name, `*Parameter`, `[]string`, or a
gradient map.  Calling them repeatedly for layers that share a parameter
increments/decrements the module reference count correctly.

The prefetch window is bounded by `PrefetchBucketSize` (parameter count) or
`PrefetchBucketElements`.  If a required gather would exceed
`MaxLiveParameters`, idle `AVAILABLE` parameters are evicted in descending
reuse-distance order.  If no legal candidate exists,
`ErrLiveParameterBudget` is returned rather than exceeding the cap.  A prefetch
that cannot fit is skipped; it never evicts a nearer future use to make room
for a farther one.

## Reduce buckets

```go
grads, _ := zero3.NewGradManager(cfg, specs)
grads.AddGradient("embed", fullLocalGrad) // accumulated locally
...
if err := grads.EndMicroStep(); err != nil { ... } // final step flushes
```

Each bucket has a contiguous `Entries` layout.  A parameter larger than
`ReduceBucketElements` receives its own `Oversized` bucket.  With
`GradAccumSteps > 1`, non-final micro-steps only accumulate locally unless
`OverlapComm` is enabled; then full/sealed buckets begin ReduceScatter at the
micro-step boundary.  The final micro-step seals the tail bucket, waits for
all reductions, snapshots the result, and clears the working set.  `Flush()`
performs the same step-end barrier on demand.

For a real multi-rank group, `DPGradientGroup` shares bucket identity
`(cycle, bucket ID)` across ranks.  Reductions are idempotent, and each
bucket's local gradient buffer is consumed atomically so an asynchronous
reduction cannot race a later micro-step.

## Exact DP verification

```go
report, err := zero3.RunDPAccumulation(cfg, specs, steps)
if err != nil {
    // report contains per-parameter mismatches and MaxAbsDiff
}
```

`steps[microStep][rank]` contains full local gradients.  The verifier:

- independently sums every rank's full local gradients to form the unsharded
  baseline;
- concatenates the owner shards produced by ReduceScatter;
- requires exact element-by-element equality (not an epsilon comparison);
- requires every engine to finish with all parameters in `NOT_AVAILABLE`;
- reports `AllNotAvailable`, `ShardsMatch`, per-parameter status, and
  `MaxAbsDiff`.

`RunDPStep` is the single-micro-step form.  `Engine.RunStep` and
`DPGradientGroup.Reset` provide exception rollback: references, prefetches,
buckets, pending local gradients, and live ledgers are cleared.

## Verification suite

The repository includes acceptance-style tests for tied weights, active
reference protection, nearest-first prefetch under a hard live budget,
reuse-distance eviction, oversized/tail buckets, multi-step accumulation,
overlap async ReduceScatter, uneven shards, exact DP conservation, and
rollback cleanup.

```sh
go test ./... -race
```
