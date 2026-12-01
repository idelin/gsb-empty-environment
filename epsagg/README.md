# epsagg — Multi-Cluster EndpointSlice Aggregation Engine

`epsagg` is a zero-external-dependency Go package that aggregates asynchronous
EndpointSlice change streams from multiple member clusters into a
topology-aware global routing table. It is designed for deterministic
simulation and testing: every time-dependent decision takes an explicit
timestamp (or an injectable `Clock` such as `FakeClock`).

Import path: `prescreen.local/ps-3587eb7d71/epsagg`

## Guarantees

- **Monotonic resourceVersion watermark per cluster.** Events with
  `RV <=` the cluster high-water mark are discarded as stale/duplicate
  replays. Watermarks are independent per `ClusterID`.
- **Topology hierarchy weighting.** `RouteTable.Select(Locality{Region, Zone})`
  classifies every route as `same-az` -> `same-region` -> `cross-region` and
  computes an integer effective weight
  `weight * tierCoefficient * healthPercent / 10000` (defaults
  `100/40/10` tier coefficients; healthy `100%`, degraded `50%`,
  cap-overflow retained unhealthy `25%`). A seeded xorshift weighted picker
  provides deterministic selection.
- **Panic Mode anti-avalanche ejection.** A scope (a region, or the whole
  table) is in Panic Mode when its healthy ratio is *strictly* below
  `PanicThresholdPercent` via exact integer comparison
  (`healthy*100 < threshold*total`; exactly 50% at threshold 50 does not
  trigger). In normal mode only fully healthy endpoints are routed. In panic
  mode degraded endpoints are kept as fallback capacity and unhealthy
  endpoints are ejected only up to
  `floor(scopeTotal * MaxEjectionPercent / 100)`; overflow unhealthy
  endpoints are retained with reduced weight (`PanicRetained`). Global panic
  switches the whole table to relaxed policy with the global cap.
- **Lease lifecycle.** A cluster whose heartbeat age exceeds
  `LeaseTimeout` becomes `Stale`: its endpoints are flagged `Stale` but
  remain routed through `StaleGrace`. At `lastHeartbeat + timeout + grace`
  the cluster becomes `Expired` and its endpoints are ejected with reason
  `lease_expired`. A fresh heartbeat recovers the cluster immediately.
- **Control-plane partition freeze.** If strictly more than half of the
  registered clusters are non-Active (`2*lost > total`), ejection is frozen:
  lease-expired endpoints are retained with `FrozenProtected` marks and no
  policy ejections are applied, protecting the existing routes. The freeze
  lifts as soon as heartbeats restore the lost count to at most half.

## Quick start

```go
clock := epsagg.NewFakeClock(time.Date(2026, 12, 2, 10, 0, 0, 0, time.UTC))
engine := epsagg.NewEngine(epsagg.Config{
    Now:                  clock.Now,
    LeaseTimeout:         10 * time.Second,
    StaleGrace:           20 * time.Second,
    PanicThresholdPercent: 50,
    MaxEjectionPercent:   20,
})

engine.RegisterCluster("cluster-a")
_ = engine.Heartbeat("cluster-a")
_, _ = engine.ApplyEvent(epsagg.Event{
    Cluster: "cluster-a", RV: 1, Type: epsagg.EventUpsert,
    Endpoint: epsagg.Endpoint{
        Key: "pod-1", Address: "10.0.0.1",
        Region: "us-east", Zone: "az-a", Weight: 100,
        Health: epsagg.HealthHealthy,
    },
})

table := engine.Advance(clock.Now())
set := table.Select(epsagg.Locality{Region: "us-east", Zone: "az-a"})
entry, _ := set.Pick(seed) // deterministic weighted pick
_ = entry
```

`Engine` is safe for concurrent `ApplyEvent` / `Heartbeat` / `Advance` use.
`RouteTable` values returned by `Advance` are immutable snapshots.

## Deterministic simulation

- `go test ./epsagg/...` runs scripted fake-clock scenarios covering
  out-of-order RV discard, topology degradation, Panic threshold boundaries
  and cap behaviour, and majority-partition freeze/recovery, plus an
  end-to-end timeline and a race-enabled concurrency smoke test.
- `go run ./cmd/eps-sim` prints a scripted multi-cluster simulation timeline.
