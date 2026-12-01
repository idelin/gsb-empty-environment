# workqueue

Dependency-free Go reconcile work queue for cloud-native operators. The package
uses only the Go standard library and supports generic comparable keys.

## Guarantees

- One key is leased by at most one worker at a time.
- Repeated `Add` calls while a key is ready are coalesced.
- `Add` while a key is executing marks it dirty; `Done` re-enqueues it exactly
  once after execution finishes.
- `AddAfter` provides clock-driven delayed enqueue.
- `AddRateLimited` uses the maximum of per-key exponential backoff and a global
  token-bucket delay.
- `Forget` resets only the per-key failure count.
- `VirtualClock` makes timers and token-bucket refill deterministic.
- Weighted deficit round-robin across priority levels prevents low-priority
  starvation.
- `ShutdownWithDrain` promotes pending timers, stops new scheduling, and waits
  for ready and executing work plus registered workers to finish.

## Example

```go
package main

import (
	"context"
	"time"

	"prescreen.local/ps-30851297df/workqueue"
)

func reconcile(ctx context.Context, key string) error {
	// Call the Kubernetes/operator reconciliation logic here.
	return nil
}

func main() {
	q := workqueue.NewQueue[string](
		workqueue.WithPriorityLevels(3, 1, 2, 4),
		workqueue.WithBackoff(100*time.Millisecond, 30*time.Second, 2),
		workqueue.WithGlobalRateLimit(100, 100),
	)

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	go q.Run(ctx, 8, func(ctx context.Context, key string) error {
		if err := reconcile(ctx, key); err != nil {
			q.AddRateLimited(key)
			return err
		}
		q.Forget(key)
		return nil
	})

	q.Add("default/example")

	drainCtx, stop := context.WithTimeout(context.Background(), 30*time.Second)
	defer stop()
	if err := q.ShutdownWithDrain(drainCtx); err != nil {
		panic(err)
	}
}
```

For deterministic tests, inject `VirtualClock`:

```go
clock := workqueue.NewVirtualClock(time.Unix(1_700_000_000, 0))
q := workqueue.NewQueue[string](
	workqueue.WithClock(clock),
	workqueue.WithBackoff(time.Second, time.Minute, 2),
	workqueue.WithGlobalRateLimit(1, 1),
)

q.AddRateLimited("default/example")
clock.Advance(time.Second)
```

## Validation

```sh
go test ./workqueue -count=1
go test -race ./workqueue -count=20
go vet ./...
```
