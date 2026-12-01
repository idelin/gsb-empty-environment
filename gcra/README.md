# gcra

Zero-dependency Go implementation of exact integer-nanosecond GCRA rate
limiting plus sharded Batch Lease quota prefetch coordination for distributed
API gateways.

Import path:

```go
import "prescreen.local/ps-ea634371eb/gcra"
```

## GCRA semantics

`Config` uses integer nanoseconds:

- `EmissionInterval`: spacing between one token/cell.
- `DelayVariationTolerance`: maximum TAT delay beyond the arrival time.

For interval `T` and tolerance `tau`, the conventional immediate burst
capacity is `floor(tau/T)+1`. `ConfigFromBurstTokens(T, B)` sets
`tau = (B-1) * T`.

`GCRA.Consume(n, now)` charges arbitrary positive `n` units and returns an
exact `RetryAfter` duration on rejection. A rejected call does not mutate TAT.
`Reserve`/`Reservation.Rollback` provides tentative reservation and refund.
`UpdateConfig` rescales the residual TAT delay by the new/old interval ratio,
rounds upward, and anchors the result at `now`; TAT never becomes negative.

## Central coordinator and edge nodes

`Coordinator` routes each key to one shard and implements `LeaseFetcher`.
`FetchLease` atomically settles a replacement lease, reserves the requested
batch through GCRA, and records expiry/config version. `ReturnLease` validates
consumption and refunds unused tokens. `ExpireDue` closes orphaned leases.

`Node` maintains one adaptive lease cache per key:

- recent consumption is tracked by fixed-window buckets;
- batch size follows `rate * TargetLeaseDuration`, clamped to
  `MinBatchTokens`/`MaxBatchTokens`;
- prefetch starts at the adaptive low watermark;
- expired leases are settled automatically by `ReapKey`/`ReapExpired` or
  the optional background loops;
- coordinator transport failures switch to a bounded per-node fallback GCRA.

For an `N`-node cluster, `ClusterFallbackConfig(central, N, 1)` gives each
node interval `central.EmissionInterval * N` and one immediate fallback token.
The aggregate sustained fallback rate is therefore at most the central rate,
and total fallback burst is bounded by `N`.

## Example

```go
cfg := gcra.MustConfigFromBurstTokens(10*time.Millisecond, 10)
coordinator := gcra.NewCoordinator(gcra.DefaultCoordinatorConfig())
if err := coordinator.UpdateConfig("tenant:route", cfg, time.Now()); err != nil {
    panic(err)
}

fallback, err := gcra.ClusterFallbackConfig(cfg, 8, 1)
if err != nil {
    panic(err)
}
node := gcra.NewNode("edge-1", coordinator, gcra.NodeOptions{
    LeaseTTL:            250 * time.Millisecond,
    TargetLeaseDuration: 100 * time.Millisecond,
    LowWaterLead:        25 * time.Millisecond,
    MinBatchTokens:      8,
    MaxBatchTokens:      64,
    FallbackConfig:      fallback,
})

result, err := node.Acquire(ctx, "tenant:route", 1, time.Now())
if err != nil {
    return err
}
if !result.Allowed {
    retryAfter := result.RetryAfter
    _ = retryAfter
}
```

`gcra.HTTPHandler` and `gcra.HTTPClient` provide a standard-library JSON
transport for `LeaseFetcher`; 429 responses reconstruct `RateLimitError` with
the exact Retry-After decision. For gRPC or another transport, implement
`LeaseFetcher` and wrap transport failures with
`gcra.ErrCoordinatorUnavailable` so nodes enter fail-safe mode.

## Tests

```bash
go test ./... -count=1
go test -race ./... -count=1
go vet ./...
```

The suite includes exact burst/steady GCRA assertions, reservation rollback,
hot reconfiguration, lease settlement/expiry, adaptive batching, offline
fallback/recovery, HTTP JSON transport, an 8-node virtual-clock cluster bound
simulation with network partitions, and an 8-node by 4-goroutine race test.
