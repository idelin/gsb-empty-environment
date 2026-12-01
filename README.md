# Continuous Batching Scheduler

`scheduler` is a dependency-free Go package for deterministic, step-level
scheduling of LLM prefill and decode work. It combines continuous batching with
chunked prefill under hard token, sequence, and KV-cache limits.

```go
import scheduler "prescreen.local/ps-d0888fbcfc"
```

## Features

- Hard per-iteration token budget (`MaxNumBatchedTokens`).
- Hard resident and per-iteration sequence limit (`MaxNumSeqs`).
- Hard KV-cache block limit with an ordered reservation log.
- Decode-first work ordering so resident generations retain TPOT.
- Multi-priority waiting queue with wait-time aging.
- Prompt and recompute contexts split into budget-sized prefill chunks.
- A sequence enters `StateDecode` only after its final prefill chunk.
- KV preemption by lowest priority then newest sequence, or newest sequence.
- Preempted requests release all blocks, preserve generated tokens, and resume
  by recomputing their `prompt + generated` context.
- A deterministic prefill leader under KV growth pressure prevents mutually
  destructive preemption cycles among chunked prefills.
- Deterministic output for identical configuration and submission order.

## Example

```go
package main

import (
	"fmt"

	scheduler "prescreen.local/ps-d0888fbcfc"
)

func main() {
	s, err := scheduler.New(scheduler.Config{
		MaxNumBatchedTokens: 8,
		MaxNumSeqs:          4,
		KVBlockCapacity:     64,
		BlockSizeTokens:     4,
		AgingInterval:       4,
	})
	if err != nil {
		panic(err)
	}

	if err := s.Submit(scheduler.Request{
		ID:           "chat-1",
		PromptTokens: 21,
		MaxNewTokens: 16,
		Priority:     10,
	}); err != nil {
		panic(err)
	}

	for !s.Done() {
		plan, err := s.Step()
		if err != nil {
			panic(err)
		}
		for _, item := range plan.Items {
			fmt.Printf(
				"step=%d req=%s phase=%s tokens=[%d,%d) budget=%d blocks=%d\n",
				plan.Iteration,
				item.RequestID,
				item.Phase,
				item.StartToken,
				item.StartToken+item.NumTokens,
				plan.UsedTokens,
				plan.AllocatedBlocks,
			)
		}
	}
}
```

## Scheduling Rules

Each `Step` performs the following deterministic sequence:

1. Order resident decode sequences by priority and least-recently-scheduled.
2. Reserve one KV slot per decode token, preempting an eligible lower-priority
   or newer resident sequence if necessary.
3. Order active and waiting prefills by effective priority.
4. Admit waiting prefills only while sequence slots remain.
5. Split each prefill into a chunk bounded by the remaining token budget, the
   optional `MaxPrefillChunkTokens`, and available KV capacity.
6. Emit the batch items, ordered reservation changes, preemptions, and finished
   requests.

Effective priority is:

```text
effective = basePriority + floor(waitSteps / AgingInterval)
```

A negative `AgingInterval` disables aging. A zero value selects the default of
8.

## KV Model

The scheduler counts one resident KV token per prompt token prefetched, plus one
per generated decode token. Runtime users must map `BatchItem.NumTokens` and
the associated block reservation to their model's actual KV layout.

All capacity-changing operations are included in `StepPlan.Reservations`.
`DeltaBlocks` is positive for reservation and negative for release. Consumers
can replay these entries to mirror the scheduler's block accounting:

```text
TotalBlocksAfter == TotalBlocksBefore + DeltaBlocks
0 <= TotalBlocksAfter <= KVBlockCapacity
```

When a sequence is preempted:

1. All its blocks are released in that iteration.
2. Its generated-token count is retained.
3. Its prefill offset returns to zero.
4. Its next prefill covers `PromptTokens + GeneratedTokens`.
5. It resumes decode only after that recompute context is fully prefetched.

## Prefill Leader

Multiple prefills may run while KV capacity is comfortable. When a growing
prefill cannot reserve its next block, the scheduler elects that prefill as the
temporary leader. Only the leader may evict another resident sequence while it
remains in prefill. Other prefills may continue within already allocated blocks
but cannot start new block-growth preemption cycles.

This gives chunked prefill a monotonic completion path and prevents two or more
prefills from repeatedly evicting and resetting each other. A decode may still
preempt the leader when decode capacity demands it; the leader flag is then
released.

The default policy protects decode sequences from prefill-driven eviction. If no
policy-eligible victim exists during a prefill allocation, the scheduler uses a
deterministic liveness fallback, records the eviction as
`prefill KV demand (liveness fallback)`, and guarantees forward progress.

## Testing

The test suite exercises:

- Exact chunk boundaries and hard token-budget enforcement.
- Decode-before-prefill mixed batches.
- Low-priority aging under continuous high-priority work.
- KV preemption, block release, and recompute-resume behavior.
- Partial-block progress when no free blocks remain.
- 500 seeded randomized workloads checking every plan's limits, reservation
  chain, resident block sum, convergence, and final token counts.
- Byte-for-byte deterministic plans across identical simulation replays.

Run:

```sh
go test -race ./...
```
